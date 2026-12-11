// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/adt/TerrainLodUpdater.hpp>
#include <noggit/formats/adt/TerrainLodAnchorPlan.hpp>
#include <noggit/formats/adt/ForeverLiquidFootprint.hpp>
#include <noggit/formats/adt/ForeverTerrainDiagnostic.hpp>
#include <noggit/formats/adt/ForeverTerrainSeam.hpp>
#include "ForeverWetFixtures.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <array>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>

using Bytes = std::vector<std::uint8_t>;
using Noggit::Formats::ADT::TerrainLodUpdater;
using Noggit::Formats::ADT::TerrainLodLayout;
namespace
{
  void require(bool ok, char const* message) { if (!ok) throw std::runtime_error(message); }

  void curtain_resegmentation_tests()
  {
    using namespace Noggit::Formats::ADT::ForeverTerrainSeam::detail;
    auto const faces = [](unsigned first, unsigned last, float a, float b) {
      SkirtPoint const a_top{{0, 2 * first}, a, false}, a_bottom{{0, 2 * first}, a - 32, true};
      SkirtPoint const b_top{{0, 2 * last}, b, false}, b_bottom{{0, 2 * last}, b - 32, true};
      return std::array{Skirt{a_top, a_bottom, b_top}, Skirt{b_top, a_bottom, b_bottom}};
    };
    Border original, subdivided, edited;
    auto const stock = faces(8, 16, 72, 64);
    original.skirt.assign(stock.begin(), stock.end());
    auto const first_half = faces(8, 12, 72, 68), second_half = faces(12, 16, 68, 64);
    subdivided.skirt.assign(first_half.begin(), first_half.end());
    subdivided.skirt.insert(subdivided.skirt.end(), second_half.begin(), second_half.end());
    std::bitset<side> affected;
    mark_skirt_changes(original, subdivided, {-1,0}, affected);
    require(affected.none(), "An exact affine skirt subdivision incorrectly requested wet seam validation.");

    auto const moved = faces(12, 16, 68, 65);
    edited.skirt.assign(first_half.begin(), first_half.end());
    edited.skirt.insert(edited.skirt.end(), moved.begin(), moved.end());
    mark_skirt_changes(subdivided, edited, {-1,0}, affected);
    require(affected.count() == 5 && affected.test(12) && affected.test(16) && !affected.test(11),
            "A changed skirt segment affected cells beyond its real affine contact.");

    auto reversed = stock;
    std::swap(reversed[1][1], reversed[1][2]);
    require(!read_curtain(reversed, {-1,0}, 8, 16), "A malformed native skirt with mixed winding was accepted.");
  }

  void put(Bytes& b, std::size_t p, std::uint32_t value)
  {
    for (int i = 0; i < 4; ++i) b.at(p + i) = static_cast<std::uint8_t>(value >> (8 * i));
  }
  void putf(Bytes& b, std::size_t p, float value)
  {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    put(b, p, bits);
  }
  void append(Bytes& b, char const* name, Bytes const& body)
  {
    auto start = b.size();
    for (int i = 3; i >= 0; --i) b.push_back(name[i]);
    b.resize(b.size() + 4);
    put(b, start + 4, static_cast<std::uint32_t>(body.size()));
    b.insert(b.end(), body.begin(), body.end());
  }
  float height(int x, int y) { return static_cast<float>(x * x + y * 3); }
  Bytes root(bool flat, float delta = 0)
  {
    Bytes result, version(4);
    put(version, 0, 18);
    append(result, "MVER", version);
    append(result, "MHDR", Bytes(64));
    for (int cy = 0; cy < 16; ++cy)
      for (int cx = 0; cx < 16; ++cx)
      {
        Bytes body(128), vertices(145 * 4);
        put(body, 4, cx); put(body, 8, cy);
        for (int row = 0, v = 0; row < 17; ++row)
          for (int col = 0; col < (row % 2 ? 8 : 9); ++col, ++v)
            putf(vertices, v * 4, (flat ? 0 : height(cx * 16 + col * 2 + row % 2, cy * 16 + row)) + delta);
        append(body, "MCVT", vertices);
        append(result, "MCNK", body);
      }
    return result;
  }
  Bytes lod(bool flat, int layout = 0, float delta = 0)
  {
    Bytes result, heights((129 * 129 + 128 * 128 + 1) * 4), header(28), skirts(2);
    std::size_t i = 0;
    for (int center = 0; center < 2; ++center)
      for (int outer = 0; outer < 129 - center; ++outer)
        for (int inner = 0; inner < 129 - center; ++inner)
        {
          int x = layout & 2 ? outer : inner, y = layout & 2 ? inner : outer;
          if (layout & 1) { x = 128 - center - x; y = 128 - center - y; }
          putf(heights, i++ * 4, (flat ? 0 : height(x * 2 + center, y * 2 + center)) + delta);
        }
    auto const skirt_height = (flat ? 0 : height(layout & 1 ? 256 : 0, layout & 1 ? 256 : 0)) + delta - 32;
    putf(heights, i * 4, skirt_height);
    putf(header, 4, std::min(delta, skirt_height));
    putf(header, 8, (flat ? 0 : height(256,256)) + delta);
    append(result, "MLHD", header); append(result, "MLVH", heights);
    append(result, "MLSI", skirts); append(result, "TEST", {1, 2, 3, 4, 5});
    return result;
  }
  template<class F> void rejects(F f)
  {
    try { f(); } catch (std::runtime_error const&) { return; }
    throw std::runtime_error("Malformed or ambiguous LOD update was accepted.");
  }
  Bytes read(std::filesystem::path const& p)
  {
    std::ifstream stream(p, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read " + p.string());
    return Bytes(std::istreambuf_iterator<char>(stream), {});
  }
  std::uint32_t get(Bytes const& b, std::size_t p)
  {
    return std::uint32_t(b.at(p)) | (std::uint32_t(b.at(p+1))<<8)
      | (std::uint32_t(b.at(p+2))<<16) | (std::uint32_t(b.at(p+3))<<24);
  }
  std::map<std::string, Bytes> bodies(Bytes const& b)
  {
    std::map<std::string, Bytes> result;
    for (std::size_t p = 0; p < b.size();)
    {
      auto size = get(b,p+4);
      require(size <= b.size()-p-8,"Bad test chunk");
      result.emplace(std::string(b.rbegin()+b.size()-p-4,b.rbegin()+b.size()-p),
                     Bytes(b.begin()+p+8,b.begin()+p+8+size));
      p += 8+size;
    }
    return result;
  }
  std::size_t body_offset(Bytes const& b, char const* name)
  {
    for (std::size_t p = 0; p < b.size(); p += 8 + get(b, p + 4))
      if (b[p] == name[3] && b[p+1] == name[2] && b[p+2] == name[1] && b[p+3] == name[0])
        return p + 8;
    throw std::runtime_error("Missing test chunk.");
  }
  Bytes noisy_flat_root(float amplitude)
  {
    auto b = root(true);
    for (int cy = 0; cy < 16; ++cy)
      for (int cx = 0; cx < 16; ++cx)
        for (int row = 0, v = 0; row < 17; ++row)
          for (int col = 0; col < (row % 2 ? 8 : 9); ++col, ++v)
          {
            auto const x = cx * 16 + col * 2 + row % 2, y = cy * 16 + row;
            // Shared chunk-border samples agree; noise is asymmetric in X/Y.
            auto const noise = amplitude * (float((x + 3*y) % 11) / 5.f - 1.f);
            putf(b, 92 + (cy * 16 + cx) * 724 + 128 + 8 + v * 4, noise);
          }
    return b;
  }
  void replay_snapshot_tests()
  {
    namespace Diagnostic = Noggit::Formats::ADT::ForeverTerrainDiagnostic;
    auto const original = root(true);
    auto const native_lod = lod(true);
    auto expected = original;
    constexpr auto edited_chunk = 12 + 72 + (4 * 16 + 2) * 724 + 8;
    putf(expected, edited_chunk + 112, 0.5f);
    putf(expected, edited_chunk + 128 + 8 + 27 * 4, -0.25f);
    auto const capture = Diagnostic::snapshot(original, native_lod, expected);
    constexpr auto edit = "base 2 4 00000000 3f000000\nroot 2 4 27 00000000 be800000\n";
    require(capture.find(std::string(edit) + "end\n") != std::string::npos,
            "Capture lost encoded base or relative heights.");
    std::istringstream good(capture);
    require(Diagnostic::replay(original, native_lod, good) == expected,
            "Replay did not reproduce the exact edited heights.");
    auto rebase = original;
    putf(rebase, edited_chunk + 112, 0.5f);
    for (unsigned i = 0; i < 145; ++i)
      putf(rebase, edited_chunk + 128 + 8 + i * 4, i == 27 ? -0.25f : -0.5f);
    auto const rebase_capture = Diagnostic::snapshot(original, native_lod, rebase);
    require(rebase_capture.find("Absolute height changes: 1\n# Relative samples changed without changing height: 144\n"
                                "# Changed chunk bases: 1\n") != std::string::npos,
            "Diagnostic counts confused absolute edits and encoding-only changes.");
    auto const input = capture.substr(0, capture.find("base 2 4 "));
    for (auto const& invalid : {input + edit, input + edit + edit + "end\n",
                                input + "root 2 4 27 00000001 3e800000\nend\n",
                                input + "root 2 4 27 00000000 7fc00000\nend\n"})
      rejects([&] { std::istringstream stream(invalid); (void)Diagnostic::replay(original, native_lod, stream); });
    rejects([&] { std::istringstream stream(capture); (void)Diagnostic::replay(original, lod(false), stream); });

    // A failed batch can involve an unchanged companion. Its replay still
    // has to authenticate both original files and contain a complete record.
    auto const empty_capture = Diagnostic::snapshot(original, native_lod, original, true);
    std::istringstream unchanged(empty_capture);
    require(Diagnostic::replay(original, native_lod, unchanged, true) == original,
            "An unchanged border companion cannot be replayed.");
    rejects([&] { std::istringstream stream(empty_capture); (void)Diagnostic::replay(original, native_lod, stream); });

    auto divergent = original;
    constexpr auto west_chunk = 10 * 16 + 15;
    constexpr auto target = 92 + west_chunk * 724 + 128 + 8 + 144 * 4;
    putf(divergent, target, 0.5f);
    auto const entries = std::array{
      Diagnostic::BorderTile{"west", original, native_lod, divergent, native_lod},
      Diagnostic::BorderTile{"east", original, native_lod, original, native_lod}
    };
    auto const report = Diagnostic::borderReport(entries, 1, 0, "Disagreement",
      [](unsigned tile, unsigned chunk, unsigned vertex) -> std::optional<std::array<float, 2>> {
        if (tile == 0 && chunk == west_chunk && vertex == 144) return std::array{0.f, 1.f};
        return std::nullopt;
      });
    require(report.find("Disagreement\ndirection 1 0") != std::string::npos
         && report.find("baseline " + Diagnostic::checksum(original) + ' ' + Diagnostic::checksum(native_lod)) != std::string::npos
         && report.find("shared ROOT 128,88 / 0,88 staged span=0.5 yards") != std::string::npos
         && report.find("tile 0 chunk 15,10 sample 144 original=0/00000000 saved=0/00000000 editor=1/3f800000 staged=0.5/3f000000") != std::string::npos
         && report.find("tile 0 chunk 15,11 sample 8 original=") != std::string::npos
         && report.find("tile 1 chunk 0,10 sample 136 original=") != std::string::npos
         && report.find("tile 1 chunk 0,11 sample 0 original=") != std::string::npos,
            "The seam diagnostic lost staged or editor heights, duplicate copies, fingerprints, or the exact discrepancy.");
  }
  void reference_tests()
  {
    for (int layout = 0; layout < 4; ++layout)
    {
      auto const inspection = TerrainLodUpdater::inspectReference(root(false), lod(false, layout));
      require(inspection.usable && !inspection.equivalent_layouts
           && inspection.unique_layout == static_cast<TerrainLodLayout>(layout)
           && inspection.candidate_layouts == (1u << layout), "Unique reference layout not identified");
    }
    auto const flat = TerrainLodUpdater::inspectReference(root(true), lod(true));
    require(flat.usable && flat.equivalent_layouts && !flat.unique_layout && flat.candidate_layouts == 15,
            "Flat reference must not claim a unique orientation");

    auto const stale = TerrainLodUpdater::inspectReference(root(false, 1000000), lod(false));
    require(!stale.usable && !stale.unique_layout && !stale.candidate_layouts
         && stale.diagnostics.find("below 50%") != std::string::npos,
            "Stale ROOT/LOD pair was accepted as a usable reference");

    // The largest score alone is insufficient: a wrong orientation can win
    // while no candidate matches even half of a stale/corrupted height table.
    auto wrong = lod(false, 2);
    auto const start = body_offset(wrong, "MLVH");
    auto const count = get(wrong, start - 4) / 4;
    for (std::size_t i = count * 2 / 5; i < count; ++i)
      putf(wrong, start + i * 4, 1000000.f);
    auto const low = TerrainLodUpdater::inspectReference(root(false), wrong);
    require(!low.usable && !low.unique_layout && low.matches[2] > low.matches[0]
         && low.matches[2] > low.matches[1] && low.matches[2] > low.matches[3],
            "Wrong best layout bypassed the minimum confidence threshold");
    rejects([&] { (void)TerrainLodUpdater::update(root(false), wrong, root(false)); });

    auto const noise = noisy_flat_root(0.00025f);
    auto const noisy = TerrainLodUpdater::inspectReference(noise, lod(true));
    require(noisy.usable && noisy.equivalent_layouts && !noisy.unique_layout,
            "Sub-tolerance flat noise should remain equivalent, not unique");
    require(TerrainLodUpdater::update(noise, lod(true), noise) == lod(true),
            "Unchanged equivalent noisy reference rewrote MLVH bytes");
    auto const updated = TerrainLodUpdater::update(root(true), lod(true), noise);
    require(TerrainLodUpdater::update(noise, updated, noise) == updated,
            "Equivalent noisy update is not byte-idempotent");
    auto const excessive_noise = noisy_flat_root(0.002f);
    require(!TerrainLodUpdater::inspectReference(excessive_noise, lod(true)).usable,
            "Different tied reference heights were accepted");
    rejects([&] { (void)TerrainLodUpdater::update(root(true), lod(true), excessive_noise); });

    auto asymmetric_holes = noise;
    put(asymmetric_holes, 92 + 60, 1);
    require(!TerrainLodUpdater::inspectReference(asymmetric_holes, lod(true)).usable,
            "Flat height tolerance must not permit different hole masks");
    auto nonfinite = noise;
    put(nonfinite, 92 + 128 + 8, 0x7fc00000);
    rejects([&] { (void)TerrainLodUpdater::inspectReference(nonfinite, lod(true)); });
  }
  using HoleCells = std::array<bool,128*128>;
  void check_bounds(Bytes const& lod)
  {
    auto const parts = bodies(lod);
    auto const& heights = parts.at("MLVH");
    auto value = [&](Bytes const& b, std::size_t at) {
      auto bits = get(b, at); float result; std::memcpy(&result, &bits, 4); return result;
    };
    float minimum = value(heights, 0), maximum = minimum;
    for (std::size_t at = 4; at < heights.size(); at += 4)
    { minimum = std::min(minimum, value(heights, at)); maximum = std::max(maximum, value(heights, at)); }
    require(value(parts.at("MLHD"), 4) == minimum && value(parts.at("MLHD"), 8) == maximum,
      "Terrain culling bounds must enclose every terrain and skirt vertex");
  }
  Bytes with_holes(Bytes b, HoleCells const& mask, int layout = 0)
  {
    for (int y = 0; y < 128; ++y)
      for (int x = 0; x < 128; ++x)
      {
        if (!mask[y*128+x]) continue;
        int gx=x, gy=y;
        if (layout&2) std::swap(gx,gy);
        if (layout&1) { gx=127-gx; gy=127-gy; }
        auto p = 92 + ((gy/8)*16+gx/8)*724;
        put(b,p,0x10000);
        int bit=(gy%8)*8+gx%8;
        auto offset=p+20+(bit/32)*4;
        put(b,offset,get(b,offset)|(1u<<(bit%32)));
      }
    return b;
  }
  Bytes mesh_lod(HoleCells const& holes, int layout = 0, bool complete_skirts = false, int requested_step = 4)
  {
    Bytes b=lod(false,layout), nodes(85*24), levels(80), indices;
    if (complete_skirts)
    {
      auto parts=bodies(b);
      auto& heights=parts["MLVH"];
      heights.resize(heights.size()+4);
      putf(heights,heights.size()-4,height(0,8)-32);
      parts["MLSI"].insert(parts["MLSI"].end(),{4,2}); // base vertex 516
      b.clear();
      for(auto name:{"MLHD","MLVH","MLSI","TEST"}) append(b,name,parts[name]);
    }
    struct Node { int x,y,size,level; };
    std::vector<Node> regions{{0,0,128,0}};
    for (std::size_t i=0;i<21;++i)
      for (int c=0;c<4;++c)
      {
        auto n=regions[i];
        regions.push_back({n.x+(c%2)*n.size/2,n.y+(c/2)*n.size/2,n.size/2,n.level+1});
      }
    auto emit=[&](std::uint16_t v) { indices.push_back(v&255);indices.push_back(v>>8); };
    for (std::size_t i=0;i<85;++i)
    {
      auto n=regions[i];
      auto step=std::min(requested_step,n.size);
      if (i==0 || i==1 || i==5 || i==21)
      {
        putf(levels,n.level*20,32.0f/(1<<n.level));
        put(levels,n.level*20+4,static_cast<std::uint32_t>(indices.size()/2));
      }
      auto first=indices.size()/2;
      put(nodes,i*24,static_cast<std::uint32_t>(first));
      for(int y=n.y;y<n.y+n.size;y+=step)
        for(int x=n.x;x<n.x+n.size;x+=step)
          if (!holes[y*128+x])
          {
            // Long edges at hole boundaries exercise boundary subdivision.
            std::uint16_t a=y*129+x, b=a+step, c=a+step*129, d=c+step;
            for(auto v:{a,c,b,b,c,d}) emit(v);
          }
      put(nodes,i*24+4,static_cast<std::uint32_t>(indices.size()/2-first));
      for(int c=0;c<4;++c)
      {
        auto child=i<21 ? i*4+1+c : 0xffff;
        nodes[i*24+16+c*2]=child&255; nodes[i*24+17+c*2]=child>>8;
      }
      if (i==0 || i==4 || i==20 || i==84)
      {
        auto p=n.level*20;
        put(levels,p+8,static_cast<std::uint32_t>(indices.size()/2-get(levels,p+4)));
        // A separate skirt list must move along with the terrain range.
        put(levels,p+12,complete_skirts?6:3);
        put(levels,p+16,static_cast<std::uint32_t>(indices.size()/2));
        emit(0);emit(33025);emit(129*4);
        if(complete_skirts) { emit(129*4);emit(33025);emit(33026); }
      }
    }
    append(b,"MLLL",levels);append(b,"MLND",nodes);append(b,"MLVI",indices);
    return b;
  }
  void check_mesh(Bytes const& b, HoleCells const& holes, bool original_skirts = true)
  {
    auto c=bodies(b);
    auto const& ix=c.at("MLVI"); auto const& levels=c.at("MLLL");
    auto index=[&](std::size_t p){return unsigned(ix.at(p*2))|(unsigned(ix.at(p*2+1))<<8);};
    auto point=[](unsigned v)->std::array<int,2> {
      require(v<33025,"Terrain references skirt vertex");
      return v<16641 ? std::array<int,2>{int(v%129)*2,int(v/129)*2}
        : std::array<int,2>{int((v-16641)%128)*2+1,int((v-16641)/128)*2+1};
    };
    auto cross=[](auto a,auto b,auto c){return (b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);};
    for(int level=0;level<4;++level)
    {
      auto start=get(levels,level*20+4), count=get(levels,level*20+8);
      std::int64_t area=0;
      std::array<unsigned,128*128> covered{};
      std::map<std::pair<unsigned,unsigned>,unsigned> edges;
      for(std::size_t i=start;i<start+count;i+=3)
      {
        auto a=point(index(i)), b=point(index(i+1)), c=point(index(i+2));
        auto ca=cross(a,b,c);
        require(ca<0,"Invalid winding after hole repair");
        area-=ca;
        for(int e=0;e<3;++e) ++edges[std::minmax(index(i+e),index(i+(e+1)%3))];
        // An asymmetric interior sample avoids the regular mesh diagonals.
        for(int y=std::min({a[1],b[1],c[1]})/2;y<(std::max({a[1],b[1],c[1]})+1)/2;++y)
          for(int x=std::min({a[0],b[0],c[0]})/2;x<(std::max({a[0],b[0],c[0]})+1)/2;++x)
          {
            std::array<double,2> q{x*2+0.6283185307179586,y*2+0.543656365691809};
            if(cross(a,b,q)<0 && cross(b,c,q)<0 && cross(c,a,q)<0)
              ++covered[y*128+x];
          }
      }
      auto hole_count=std::count(holes.begin(),holes.end(),true);
      require(area==(128*128-hole_count)*8,"Repaired LOD surface area differs");
      if (!hole_count)
        for(auto const& [edge,uses]:edges)
        {
          auto a=point(edge.first),b=point(edge.second);
          bool outer=(a[0]==b[0] && (a[0]==0 || a[0]==256))
            || (a[1]==b[1] && (a[1]==0 || a[1]==256));
          require(uses==(outer?1u:2u),"Unstitched node boundary or non-manifold edge");
        }
      for(int i=0;i<128*128;++i)
        require(covered[i]==(holes[i]?0u:1u),"Overlapping terrain or incorrect remaining hole");
      auto skirt=get(levels,level*20+16);
      if(original_skirts)
        require(get(levels,level*20+12)>=3 && index(skirt)==0 && index(skirt+1)==33025
          && index(skirt+2)==129*4,"Skirt list changed during hole repair");
      for (std::size_t i=skirt;i<skirt+get(levels,level*20+12);++i)
        require(index(i)<c.at("MLVH").size()/4,"Skirt index outside height table");
    }
  }
  void calibration_tests()
  {
    auto const reference_root=root(false), reference=mesh_lod({});
    auto current=reference;
    auto hp=body_offset(current,"MLVH"),header=body_offset(current,"MLHD");
    for(std::size_t i=0;i<bodies(current)["MLVH"].size()/4;++i)putf(current,hp+i*4,1000000.f);
    for(unsigned i=4;i<28;i+=4)putf(current,header+i,500.f+i);
    current[body_offset(current,"TEST")]=42;
    auto calibrated=TerrainLodUpdater::calibrateReference(reference_root,reference,current);
    auto expected=current;
    std::copy_n(reference.begin()+hp,bodies(reference)["MLVH"].size(),expected.begin()+hp);
    require(calibrated==expected,"Calibration changed non-height template bytes");
    require(TerrainLodUpdater::inspectReference(reference_root,calibrated).usable,
            "Calibrated template is not coherent with its reference ROOT");
    require(bodies(TerrainLodUpdater::update(reference_root,calibrated,root(false,5)))["MLVH"]
            ==bodies(lod(false,0,5))["MLVH"],"Calibrated template did not update from the current ROOT");
    auto liquid=current;
    append(liquid,"MLLN",{1,2,3});append(liquid,"MLLN",{4,5,6});
    auto with_liquid=TerrainLodUpdater::calibrateReference(reference_root,reference,liquid);
    auto liquid_expected=liquid;
    std::copy_n(reference.begin()+hp,bodies(reference)["MLVH"].size(),liquid_expected.begin()+hp);
    require(with_liquid==liquid_expected,"Calibration altered repeated liquid chunks");
    for(auto const* name:{"MLVI","MLND","MLLL","MLSI","MLHD"})
    {
      auto bad=current;bad[body_offset(bad,name)]^=1;
      rejects([&]{(void)TerrainLodUpdater::calibrateReference(reference_root,reference,bad);});
    }
    rejects([&]{(void)TerrainLodUpdater::calibrateReference(root(false,1000000),reference,current);});
    auto versioned=reference,versioned_current=current;Bytes version(4);put(version,0,18);
    append(versioned,"MVER",version);put(version,0,19);append(versioned_current,"MVER",version);
    rejects([&]{(void)TerrainLodUpdater::calibrateReference(reference_root,versioned,versioned_current);});
    auto changed_count=bodies(current);changed_count["MLVH"].resize(changed_count["MLVH"].size()+4);
    changed_count["MLSI"].resize(changed_count["MLSI"].size()+2);Bytes extra;
    for(auto const& [name,bytes]:changed_count)append(extra,name.c_str(),bytes);
    rejects([&]{(void)TerrainLodUpdater::calibrateReference(reference_root,reference,extra);});
  }
  void sparse_refinement_tests()
  {
    auto before=root(false),after=before,original=mesh_lod({},0,true,128);
    for(int cy=0;cy<16;++cy) for(int cx=0;cx<16;++cx)
      for(int row=0,v=0;row<17;++row)
        for(int col=0;col<(row%2?8:9);++col,++v)
        {
          int x=cx*16+col*2+row%2,y=cy*16+row;
          putf(before,92+(cy*16+cx)*724+136+v*4,float(x+3*y));
          float h=float(x+3*y)+120.f*std::sin(x*.04f)*std::cos(y*.03f)+14.f*std::sin(x*.21f+y*.09f);
          putf(after,92+(cy*16+cx)*724+136+v*4,h);
        }
    auto hp=body_offset(original,"MLVH"),header=body_offset(original,"MLHD");
    for(unsigned i=0;i<33025;++i)
    {
      auto v=i<16641?i:i-16641;unsigned side=i<16641?129:128,center=i<16641?0:1;
      putf(original,hp+i*4,float(2*(v%side)+center+3*(2*(v/side)+center)));
    }
    putf(original,hp+33025*4,-32);putf(original,hp+33026*4,24-32);
    putf(original,header+4,-32);putf(original,header+8,1024);
    auto result=TerrainLodUpdater::update(before,original,after);
    check_mesh(result,{},false);check_bounds(result);
    require(TerrainLodUpdater::update(after,result,after,nullptr,true)==result,
            "Sparse multi-pass terrain refinement is not byte-idempotent");
  }
  void native_preservation_tests()
  {
    HoleCells inherited_holes{};
    inherited_holes[120 * 128 + 120] = true;
    auto const before = with_holes(root(false), inherited_holes);
    auto after = before;
    auto original = mesh_lod({}, 0, true);
    constexpr std::size_t center = 129 * 129;
    constexpr std::size_t untouched = center + 101;
    auto const height_offset = body_offset(original, "MLVH");
    // A native LOD sample is allowed to differ from ROOT. Its bytes must
    // survive a no-edit save and a separate edit elsewhere in the tile.
    putf(original, height_offset + untouched * 4, 123.5f);
    require(TerrainLodUpdater::update(before, original, before, nullptr, false, true) == original,
            "Native no-edit export changed authored samples or topology.");
    constexpr std::size_t first_mcvt = 92 + 128 + 8;
    auto small_edit = before;
    putf(small_edit, first_mcvt + 9 * 4, std::nextafter(height(1, 1), 5.0f));
    auto const small_result = TerrainLodUpdater::update(before, original, small_edit, nullptr, false, true);
    require(get(small_result, height_offset + center * 4) == get(small_edit, first_mcvt + 9 * 4),
            "A one-ULP native ROOT edit was discarded in MLVH.");
    putf(after, first_mcvt + 9 * 4, height(1, 1) + 15.0f);
    auto const result = TerrainLodUpdater::update(before, original, after, nullptr, false, true);
    auto const old_chunks = bodies(original), new_chunks = bodies(result);
    auto const& old_heights = old_chunks.at("MLVH");
    auto const& new_heights = new_chunks.at("MLVH");
    require(old_heights.size() == new_heights.size(), "Interior edit changed the native skirt table.");
    for (std::size_t i = 0; i < old_heights.size() / 4; ++i)
      require((get(old_heights, i * 4) != get(new_heights, i * 4)) == (i == center),
              "Native edit changed an unrelated height sample or missed its own sample.");
    require(old_chunks.at("TEST") == new_chunks.at("TEST"), "Native edit changed an opaque chunk.");
    auto const& old_nodes = old_chunks.at("MLND");
    auto const& new_nodes = new_chunks.at("MLND");
    auto const& old_indices = old_chunks.at("MLVI");
    auto const& new_indices = new_chunks.at("MLVI");
    for (std::size_t i = 0; i < 85; ++i)
    {
      auto const old_start = get(old_nodes, i * 24) * 2, new_start = get(new_nodes, i * 24) * 2;
      auto const old_length = get(old_nodes, i * 24 + 4) * 2, new_length = get(new_nodes, i * 24 + 4) * 2;
      if (i == 0 || i == 1 || i == 5 || i == 21)
        require(new_length > old_length, "Native edit did not refine the affected corner node.");
      else
        require(old_length == new_length && std::equal(old_indices.begin() + old_start,
                  old_indices.begin() + old_start + old_length, new_indices.begin() + new_start),
                "Native edit refined an unrelated node.");
    }
    check_mesh(result, {});
    require(TerrainLodUpdater::update(after, result, after, nullptr, false, true) == result,
            "Reopened native terrain edit is not byte-idempotent.");
    rejects([&] { (void)TerrainLodUpdater::update(before, original, root(false), nullptr, false, true); });
    auto wet_lod = original;
    append(wet_lod, "MLLD", {1, 2, 3, 4});
    require(TerrainLodUpdater::update(before, wet_lod, before, nullptr, false, true) == wet_lod,
            "An unchanged native liquid chunk was rebuilt.");
    rejects([&] { (void)TerrainLodUpdater::update(before, wet_lod, after, nullptr, false, true); });
  }

  struct FixtureChunk
  {
    std::string tag;
    std::size_t body;
    std::size_t size;
  };

  std::vector<FixtureChunk> fixtureChunks(Bytes const& bytes, std::size_t cursor, std::size_t end)
  {
    require(cursor <= end && end <= bytes.size(), "Invalid fixture chunk range.");
    std::vector<FixtureChunk> chunks;
    while (cursor < end)
    {
      require(end - cursor >= 8, "Truncated fixture chunk header.");
      auto const size = get(bytes, cursor + 4);
      require(size <= end - cursor - 8, "Truncated fixture chunk body.");
      chunks.push_back({std::string{char(bytes[cursor + 3]), char(bytes[cursor + 2]),
                                    char(bytes[cursor + 1]), char(bytes[cursor])}, cursor + 8, size});
      cursor += 8 + size;
    }
    return chunks;
  }

  float fixtureFloat(Bytes const& bytes, std::size_t offset)
  {
    auto const bits = get(bytes, offset);
    float result;
    std::memcpy(&result, &bits, 4);
    require(std::isfinite(result), "Non-finite fixture height.");
    return result;
  }

  struct FixtureHeight
  {
    std::size_t offset;
    float base;
  };

  FixtureHeight fixtureCellCenter(Bytes const& root_bytes, unsigned x, unsigned y)
  {
    require(x < 128 && y < 128, "Fixture cell is outside the tile.");
    for (auto const& chunk : fixtureChunks(root_bytes, 0, root_bytes.size()))
    {
      if (chunk.tag != "MCNK") continue;
      require(chunk.size >= 128, "Incomplete fixture MCNK header.");
      if (get(root_bytes, chunk.body + 4) != x / 8 || get(root_bytes, chunk.body + 8) != y / 8)
        continue;
      for (auto const& terrain : fixtureChunks(root_bytes, chunk.body + 128, chunk.body + chunk.size))
      {
        if (terrain.tag != "MCVT") continue;
        require(terrain.size == 145 * 4, "Invalid fixture MCVT size.");
        return {terrain.body + 4 * (17 * (y % 8) + 9 + (x % 8)), fixtureFloat(root_bytes, chunk.body + 112)};
      }
    }
    throw std::runtime_error("Missing fixture MCVT.");
  }

  Bytes adjustFixtureCenter(Bytes before, unsigned x, unsigned y, float delta)
  {
    auto const sample = fixtureCellCenter(before, x, y);
    putf(before, sample.offset, fixtureFloat(before, sample.offset) + delta);
    return before;
  }

  std::vector<FixtureHeight> fixtureCornerCopies(Bytes const& root_bytes, unsigned x, unsigned y)
  {
    require(x <= 128 && y <= 128, "Fixture corner is outside the tile.");
    std::vector<FixtureHeight> copies;
    for (auto const& chunk : fixtureChunks(root_bytes, 0, root_bytes.size()))
    {
      if (chunk.tag != "MCNK") continue;
      require(chunk.size >= 128, "Incomplete fixture MCNK header.");
      auto const cx = get(root_bytes, chunk.body + 4) * 8;
      auto const cy = get(root_bytes, chunk.body + 8) * 8;
      if (x < cx || x > cx + 8 || y < cy || y > cy + 8) continue;
      for (auto const& terrain : fixtureChunks(root_bytes, chunk.body + 128, chunk.body + chunk.size))
      {
        if (terrain.tag != "MCVT") continue;
        require(terrain.size == 145 * 4, "Invalid fixture MCVT size.");
        copies.push_back({terrain.body + 4 * (17 * (y - cy) + x - cx), fixtureFloat(root_bytes, chunk.body + 112)});
      }
    }
    require(!copies.empty(), "Missing fixture MCVT corner.");
    return copies;
  }

  enum class FixtureBrush { Sculpt, Flatten, Blur };

  struct BrushStroke
  {
    float x;
    float y;
    float radius; // Native terrain cells; each spans TILESIZE / 128 world yards.
    float strength;
    FixtureBrush tool = FixtureBrush::Sculpt;
    float target = 0; // Horizontal plane used by Flatten.
  };

  constexpr std::size_t native_grid_vertices = 129 * 129 + 128 * 128;

  std::size_t brushLodIndex(unsigned x, unsigned y, TerrainLodLayout layout)
  {
    auto const transform = static_cast<unsigned>(layout);
    if (transform & 1) { x = 256 - x; y = 256 - y; }
    if (transform & 2) std::swap(x, y);
    if (x & 1) return 129 * 129 + (y / 2) * 128 + x / 2;
    return (y / 2) * 129 + x / 2;
  }

  struct BrushPatch
  {
    Bytes root;
    std::vector<bool> touched = std::vector<bool>(native_grid_vertices);
    std::size_t copied_vertices = 0;
  };

  BrushPatch applyBrush(Bytes const& source, BrushStroke stroke, TerrainLodLayout layout)
  {
    // Sculpt and horizontal Flatten use the native linear falloff with an
    // inner radius of zero. Blur uses a snapshot-weighted equivalent over
    // the same terrain grid so it does not depend on editor traversal order.
    struct Vertex { std::size_t offset; unsigned x, y; float base, height; };
    std::vector<Vertex> affected;
    std::vector<float> originals(native_grid_vertices);
    for (auto const& chunk : fixtureChunks(source, 0, source.size()))
    {
      if (chunk.tag != "MCNK") continue;
      require(chunk.size >= 128, "Incomplete brush fixture MCNK.");
      auto const cx = get(source, chunk.body + 4) * 16;
      auto const cy = get(source, chunk.body + 8) * 16;
      auto const base = fixtureFloat(source, chunk.body + 112);
      for (auto const& part : fixtureChunks(source, chunk.body + 128, chunk.body + chunk.size))
      {
        if (part.tag != "MCVT") continue;
        require(part.size == 145 * 4, "Incomplete brush fixture MCVT.");
        for (unsigned row = 0, vertex = 0; row < 17; ++row)
          for (unsigned column = 0; column < (row % 2 ? 8 : 9); ++column, ++vertex)
          {
            auto const x = cx + 2 * column + row % 2;
            auto const y = cy + row;
            auto const offset = part.body + vertex * 4;
            auto const height = base + fixtureFloat(source, offset);
            originals[brushLodIndex(x, y, layout)] = height;
            if (std::hypot(x * 0.5f - stroke.x, y * 0.5f - stroke.y) < stroke.radius)
              affected.push_back({offset, x, y, base, height});
          }
      }
    }

    auto const blur_target = [&](Vertex const& vertex)
    {
      auto const radius = static_cast<int>(std::ceil(2 * stroke.radius));
      auto const vx = static_cast<int>(vertex.x), vy = static_cast<int>(vertex.y);
      auto const min_x = std::max(vx - radius, 0), max_x = std::min(vx + radius, 256);
      float sum = 0, weights = 0;
      for (int y = std::max(vy - radius, 0); y <= std::min(vy + radius, 256); ++y)
        for (int x = min_x + ((min_x ^ y) & 1); x <= max_x; x += 2)
        {
          auto const weight = 1.f - std::hypot((x - vx) * 0.5f, (y - vy) * 0.5f) / stroke.radius;
          if (weight <= 0.f) continue;
          sum += originals[brushLodIndex(x, y, layout)] * weight;
          weights += weight;
        }
      return sum / weights;
    };
    BrushPatch output{source};
    for (auto const& vertex : affected)
    {
      auto const distance = std::hypot(vertex.x * 0.5f - stroke.x, vertex.y * 0.5f - stroke.y);
      auto const amount = stroke.strength * (1.f - distance / stroke.radius);
      float height = vertex.height + amount;
      if (stroke.tool != FixtureBrush::Sculpt)
      {
        auto const target = stroke.tool == FixtureBrush::Blur ? blur_target(vertex) : stroke.target;
        height = vertex.height * (1.f - amount) + target * amount;
      }
      auto const relative = height - vertex.base;
      if (vertex.base + relative == vertex.height) continue;
      putf(output.root, vertex.offset, relative);
      output.touched[brushLodIndex(vertex.x, vertex.y, layout)] = true;
      ++output.copied_vertices;
    }
    require(std::count(output.touched.begin(), output.touched.end(), true) > 1,
            "The brush fixture must change multiple physical terrain vertices.");
    return output;
  }

  void native_liquid_apron_tests()
  {
    using Noggit::Formats::ADT::ForeverLiquid::hasApronRisk;
    auto const original = root(false);
    using Neighbors = std::vector<std::array<int, 2>>;
    require(TerrainLodUpdater::changedApronNeighbors(original, original).empty(),
            "No terrain edit should require a neighbor's liquid LOD.");
    require(TerrainLodUpdater::changedApronNeighbors(original, adjustFixtureCenter(original, 2, 67, 1.f)).empty(),
            "An interior terrain edit should not require a neighboring apron.");
    require(TerrainLodUpdater::changedApronNeighbors(original, adjustFixtureCenter(original, 1, 67, 1.f))
              == Neighbors{{-1, 0}}, "A dry-side seam edit missed its wet neighbor.");
    require(TerrainLodUpdater::changedApronNeighbors(original, adjustFixtureCenter(original, 127, 126, 1.f))
              == Neighbors{{0, 1}, {1, 0}, {1, 1}}, "A corner edit missed a diagonal or side neighbor.");

    Bytes dry_lod, version(4);
    put(version, 0, 18);
    append(dry_lod, "MVER", version);
    auto const terrain = mesh_lod({}, 0, true);
    dry_lod.insert(dry_lod.end(), terrain.begin(), terrain.end());
    auto const header = body_offset(dry_lod, "MLHD");
    putf(dry_lod, header + 20, 1.f);
    putf(dry_lod, header + 24, -1.f);
    require(!hasApronRisk(dry_lod), "A verified dry neighbor blocked a border edit.");
    auto wet_lod = dry_lod;
    append(wet_lod, "MASD", {1, 2, 3});
    require(hasApronRisk(wet_lod), "Neighbor liquid markers were ignored when the header had empty bounds.");
    putf(dry_lod, header + 20, 0.f);
    putf(dry_lod, header + 24, 0.f);
    require(hasApronRisk(dry_lod), "Neighbor liquid bounds without supported chunks were treated as dry.");
    rejects([] { (void)hasApronRisk({}); });
  }

  Bytes nonTerrainLod(Bytes const& lod_bytes)
  {
    Bytes unchanged;
    for (auto const& chunk : fixtureChunks(lod_bytes, 0, lod_bytes.size()))
    {
      if (chunk.tag == "MLVH" || chunk.tag == "MLSI" || chunk.tag == "MLND"
          || chunk.tag == "MLVI" || chunk.tag == "MLLL")
        continue;
      auto const first = unchanged.size();
      unchanged.insert(unchanged.end(), lod_bytes.begin() + chunk.body - 8,
                       lod_bytes.begin() + chunk.body + chunk.size);
      // Only MLHD's terrain bounds are expected to change. In particular,
      // leave its liquid bounds and repeated MLL* chunks in the comparison.
      if (chunk.tag == "MLHD")
      {
        require(chunk.size == 28, "Fixture MLHD layout differs.");
        std::fill_n(unchanged.begin() + first + 12, 8, 0);
      }
    }
    return unchanged;
  }

  void checkOneLodSample(Bytes const& before, Bytes const& changed, TerrainLodLayout layout,
                        unsigned x, unsigned y)
  {
    constexpr std::size_t corner_count = 129 * 129;
    constexpr std::size_t grid_count = corner_count + 128 * 128;
    auto const transform = static_cast<unsigned>(layout);
    if (transform & 1) { x = 127 - x; y = 127 - y; }
    auto const index = corner_count + ((transform & 2) ? x * 128 + y : y * 128 + x);
    auto const first = body_offset(before, "MLVH");
    auto const second = body_offset(changed, "MLVH");
    require(get(before, first - 4) >= grid_count * 4 && get(changed, second - 4) >= grid_count * 4,
            "Wet fixture LOD grid is truncated.");
    for (std::size_t i = 0; i < grid_count; ++i)
      require((get(before, first + i * 4) != get(changed, second + i * 4)) == (i == index),
              "Dry edit missed its LOD sample or changed another grid sample.");
  }

  void checkWetFixtureDryEdit(Bytes const& root_bytes, Bytes const& original, unsigned x, unsigned y,
                              float delta = 1.f)
  {
    auto const inspection = TerrainLodUpdater::inspectReference(root_bytes, original);
    require(inspection.usable && inspection.unique_layout.has_value(), "Wet fixture orientation is uncertain.");
    auto const edited = adjustFixtureCenter(root_bytes, x, y, delta);
    auto const updated = TerrainLodUpdater::update(root_bytes, original, edited, nullptr, false, true);
    checkOneLodSample(original, updated, *inspection.unique_layout, x, y);
    require(nonTerrainLod(updated) == nonTerrainLod(original),
            "Dry terrain changed native liquid, unknown chunks, or unrelated MLHD bytes.");
    check_bounds(updated);
    require(TerrainLodUpdater::update(edited, updated, edited, nullptr, false, true) == updated,
            "Reopened wet fixture changed on a no-edit save.");

    auto const second_edit = adjustFixtureCenter(edited, x + 1, y, delta);
    auto const second_save = TerrainLodUpdater::update(edited, updated, second_edit, nullptr, false, true);
    checkOneLodSample(updated, second_save, *inspection.unique_layout, x + 1, y);
    require(nonTerrainLod(second_save) == nonTerrainLod(original),
            "A second dry edit changed asset bytes that the first edit preserved.");
  }

  struct FixtureWater
  {
    unsigned type;
    unsigned object;
    float base_height;
  };

  // Read the authored coverage of a selected stock test cell independently
  // of the exporter's footprints and shoreline buffer.
  std::optional<FixtureWater> fixtureWater(Bytes const& root_bytes, unsigned x, unsigned y)
  {
    auto const mh2o = body_offset(root_bytes, "MH2O");
    auto const entry = mh2o + ((y / 8) * 16 + (x / 8)) * 12;
    auto const layers = get(root_bytes, entry + 4);
    if (!layers) return std::nullopt;
    auto const instances = mh2o + get(root_bytes, entry);
    auto const bit = (y % 8) * 8 + (x % 8);
    std::optional<FixtureWater> result;
    for (unsigned layer = 0; layer < layers; ++layer)
    {
      auto const instance = instances + 24 * layer;
      require(get(root_bytes, instance + 12) == 0x08080000, "Wet fixture liquid rectangle differs.");
      auto const mask = get(root_bytes, instance + 16);
      if (mask && !(root_bytes.at(mh2o + mask + bit / 8) & (1u << (bit % 8))))
        continue;
      require(!result, "Unexpected overlapping water at the selected wet fixture cell.");
      auto const identity = get(root_bytes, instance);
      result = FixtureWater{identity & 0xFFFFu, identity >> 16, fixtureFloat(root_bytes, instance + 4)};
    }
    return result;
  }

  float fixtureTerrainHeight(Bytes const& root_bytes, unsigned x, unsigned y)
  {
    auto const sample = fixtureCellCenter(root_bytes, x, y);
    return sample.base + fixtureFloat(root_bytes, sample.offset);
  }

  void checkTerrainRefusal(Bytes const& native_root, Bytes const& native_lod,
                           Bytes const& edited, std::string_view reason)
  {
    try
    {
      (void)TerrainLodUpdater::update(native_root, native_lod, edited, nullptr, false, true);
    }
    catch (std::runtime_error const& failure)
    {
      auto const message = std::string_view{failure.what()};
      if (!message.starts_with(reason))
        throw std::runtime_error("Wrong wet edit diagnostic: " + std::string(message));
      return;
    }
    throw std::runtime_error("Terrain change was accepted instead of: " + std::string(reason));
  }

  void checkWetFixtureRefusal(Bytes const& native_root, Bytes const& native_lod,
                              unsigned x, unsigned y, float delta,
                              std::string_view reason = "Terrain edit intersects native liquid coverage or its shoreline buffer")
  {
    checkTerrainRefusal(native_root, native_lod, adjustFixtureCenter(native_root, x, y, delta), reason);
  }

  void nativePairedSeamFixture(std::filesystem::path const& directory, std::istream& pending_capture)
  {
    using Noggit::Formats::ADT::TerrainLodBorderTile;
    auto const west_root = read(directory / "azeroth_31_26.adt");
    auto const west_lod = read(directory / "azeroth_31_26_lod.adt");
    auto const east_root = read(directory / "azeroth_32_26.adt");
    auto const east_lod = read(directory / "azeroth_32_26_lod.adt");

    bool mismatch_rejected = false;
    try
    {
      (void)Noggit::Formats::ADT::ForeverTerrainDiagnostic::replay(west_root, west_lod, pending_capture);
    }
    catch (std::runtime_error const& error)
    {
      require(std::string_view{error.what()} == "Snapshot baseline does not match the supplied ROOT and LOD files.",
              "The pending Windows capture failed for a reason other than its baseline mismatch.");
      mismatch_rejected = true;
    }
    require(mismatch_rejected, "The two-row capture requires the exact source files from the user's project.");

    auto alter_border = [&](unsigned row, std::array<float, 2> const& amounts, Bytes& west, Bytes& east)
    {
      for (unsigned y : {row, row + 1})
      {
        auto const left = fixtureCornerCopies(west_root, 128, y);
        auto const right = fixtureCornerCopies(east_root, 0, y);
        auto const before = left.back().base + fixtureFloat(west_root, left.back().offset);
        auto const target = before + amounts[y - row];
        for (auto const& corner : left)
        {
          require(std::abs(corner.base + fixtureFloat(west_root, corner.offset) - before) < 0.00001f,
                  "Source tile's copies disagree at the regression seam.");
          putf(west, corner.offset, target - corner.base);
        }
        for (auto const& corner : right)
        {
          require(std::abs(corner.base + fixtureFloat(east_root, corner.offset) - before) < 0.00001f,
                  "Neighbor tile's copies disagree at the regression seam.");
          putf(east, corner.offset, target - corner.base);
        }
      }
    };
    auto const deferred = [](Bytes const& original, Bytes const& lod, Bytes const& edited,
                             std::vector<std::array<int, 2>>* changed_borders = nullptr)
    {
      return TerrainLodUpdater::update(original, lod, edited, nullptr, false, true, true, changed_borders);
    };
    auto const verify = [](TerrainLodBorderTile const& west, TerrainLodBorderTile const& east)
    {
      TerrainLodUpdater::verifySharedBorder(west, east, 1, 0);
      TerrainLodUpdater::verifySharedBorder(east, west, -1, 0);
    };
    auto const west_layout = TerrainLodUpdater::inspectReference(west_root, west_lod).unique_layout;
    auto const east_layout = TerrainLodUpdater::inspectReference(east_root, east_lod).unique_layout;
    require(west_layout && east_layout, "The paired seam fixture requires each tile's verified LOD orientation.");
    auto coarse_only = west_lod;
    auto const west_height_table = body_offset(west_lod, "MLVH");
    auto const corner = west_height_table + 4 * brushLodIndex(256, 256, *west_layout);
    putf(coarse_only, corner, fixtureFloat(west_lod, corner) + 0.125f);
    std::vector<std::array<int, 2>> const corner_neighbors{{0, 1}, {1, 0}, {1, 1}};
    using Noggit::Formats::ADT::ForeverTerrainSeam::changed_directions;
    require(changed_directions(west_lod, coarse_only, 1u << static_cast<unsigned>(*west_layout)) == corner_neighbors,
            "A coarse-only corner change must schedule its two cardinal and its diagonal companion tiles.");

    struct SeamEdit { unsigned row; std::array<float, 2> amounts; };
    // The last case reproduces the user-reported deltas independently on
    // both matching fixture edges. It does not replay the unmatched capture.
    constexpr std::array edits{
      SeamEdit{80, {0.125f, 0.125f}},
      SeamEdit{117, {0.125f, 0.125f}},
      SeamEdit{117, {0.012454986572265625f, 0.0366992950439453125f}},
    };
    for (auto const& [row, amounts] : edits)
    {
      for (unsigned y : {row, row + 1})
        require(!fixtureWater(west_root, 127, y) && !fixtureWater(east_root, 0, y),
                "The seam test cells must be dry on both adjacent tiles.");
      auto west = west_root, east = east_root;
      alter_border(row, amounts, west, east);
      checkTerrainRefusal(west_root, west_lod, west,
                          "Terrain edit reaches the shared border of a native liquid tile.");
      std::vector<std::array<int, 2>> west_borders, east_borders;
      auto const west_export = deferred(west_root, west_lod, west, &west_borders);
      auto const east_export = deferred(east_root, east_lod, east, &east_borders);
      require(std::ranges::find(west_borders, std::array{1, 0}) != west_borders.end()
           && std::ranges::find(east_borders, std::array{-1, 0}) != east_borders.end(),
              "The changed coarse edges must schedule each tile's companion for validation.");
      TerrainLodBorderTile const left{west_root, west_lod, west, west_export};
      TerrainLodBorderTile const right{east_root, east_lod, east, east_export};
      verify(left, right);
      require(west_export != west_lod && east_export != east_lod
           && nonTerrainLod(west_export) == nonTerrainLod(west_lod)
           && nonTerrainLod(east_export) == nonTerrainLod(east_lod),
              "A verified two-tile seam edit failed to update terrain or changed native liquid bytes.");
      for (unsigned y : {row, row + 1})
      {
        auto const authored = fixtureCornerCopies(west, 128, y).back();
        auto const expected = authored.base + fixtureFloat(west, authored.offset);
        auto const left_sample = body_offset(west_export, "MLVH") + 4 * brushLodIndex(256, 2 * y, *west_layout);
        auto const right_sample = body_offset(east_export, "MLVH") + 4 * brushLodIndex(0, 2 * y, *east_layout);
        require(std::abs(fixtureFloat(west_export, left_sample) - expected) < 0.00001f
             && std::abs(fixtureFloat(east_export, right_sample) - expected) < 0.00001f,
                "Both visible terrain LOD grids must carry the authored shared-edge heights.");
      }
      require(deferred(west_root, west_lod, west) == west_export && deferred(east_root, east_lod, east) == east_export,
              "Replaying a verified two-tile border edit produced different export bytes.");
      require(deferred(west, west_export, west) == west_export && deferred(east, east_export, east) == east_export,
              "Reopening both sides of the seam changed bytes without an edit.");

      TerrainLodBorderTile const unchanged_neighbor{east_root, east_lod, east_root, east_lod};
      rejects([&] { verify(left, unchanged_neighbor); });
      Bytes const malformed_neighbor;
      rejects([&] { verify(left, {east_root, malformed_neighbor, east, east_export}); });
      if (row == 80)
      {
        auto mismatched = east_export;
        // Stock LOD levels 1 through 3 reference the right tile's west
        // edge vertex (0,80). A matching ROOT alone cannot prove this seam.
        auto const sample = body_offset(mismatched, "MLVH") + 4 * brushLodIndex(0, 2 * row, *east_layout);
        putf(mismatched, sample, fixtureFloat(mismatched, sample) + 0.5f);
        rejects([&] { verify(left, {east_root, east_lod, east, mismatched}); });
      }
    }

    // A dry interior vertex can fall in the neighboring raster's apron even
    // when it has no matching vertex on the physical shared edge.
    auto const west_inner = adjustFixtureCenter(west_root, 127, 80, 0.125f);
    auto const west_inner_export = deferred(west_root, west_lod, west_inner);
    verify({west_root, west_lod, west_inner, west_inner_export}, {east_root, east_lod, east_root, east_lod});
    require(nonTerrainLod(west_inner_export) == nonTerrainLod(west_lod),
            "The one-sided dry apron edit changed native liquid bytes.");

    auto west = west_root, east = east_root;
    require(fixtureWater(west_root, 127, 26).has_value() && fixtureWater(east_root, 0, 26).has_value(),
            "The negative seam control must reach authored ocean on both tiles.");
    alter_border(26, {0.125f, 0.125f}, west, east);
    rejects([&] { (void)deferred(west_root, west_lod, west); });
    rejects([&] { (void)deferred(east_root, east_lod, east); });
  }

  Bytes checkBrushSave(Bytes const& native_root, Bytes const& native_lod, BrushPatch const& brush)
  {
    auto const result = TerrainLodUpdater::update(native_root, native_lod, brush.root, nullptr, false, true);
    require(result != native_lod, "A multi-vertex dry brush did not update terrain LOD.");
    require(nonTerrainLod(result) == nonTerrainLod(native_lod), "A dry brush changed native liquid or opaque bytes.");
    auto const before = body_offset(native_lod, "MLVH"), after = body_offset(result, "MLVH");
    for (std::size_t index = 0; index < native_grid_vertices; ++index)
      require(brush.touched[index] || get(native_lod, before + index * 4) == get(result, after + index * 4),
              "The brush changed an untouched native LOD grid sample.");
    check_bounds(result);
    return result;
  }

  void checkBrushStrokes(Bytes const& native_root, Bytes const& native_lod, std::string_view tile)
  {
    auto const inspection = TerrainLodUpdater::inspectReference(native_root, native_lod);
    require(inspection.usable && inspection.unique_layout.has_value(), "Brush fixture orientation is uncertain.");
    auto const layout = *inspection.unique_layout;
    auto const accept = [&](BrushStroke stroke)
    {
      checkBrushSave(native_root, native_lod, applyBrush(native_root, stroke, layout));
    };
    auto const refuse = [&](BrushStroke stroke, std::string_view reason)
    {
      auto const patched = applyBrush(native_root, stroke, layout);
      checkTerrainRefusal(native_root, native_lod, patched.root, reason);
    };
    constexpr std::string_view shoreline = "Terrain edit intersects native liquid coverage or its shoreline buffer";
    constexpr std::string_view apron = "Terrain edit reaches the shared border of a native liquid tile";
    if (tile == "32_26")
    {
      // Five vertices beside the ocean were rejected even though the
      // affected far-LOD surface stays above the verified dry ocean halo.
      accept({17.5f, 34.5f, 0.8f, 0.3f});
      // A boundary-only contact also used to reject this larger brush.
      accept({17.5f, 35.5f, 1.25f, 0.75f});
      accept({22.5f, 46.5f, 5.f, 2.f});
      accept({22.5f, 46.5f, 5.f, 10.f});
      refuse({22.5f, 46.5f, 5.f, -25.f}, "Terrain LOD changes in a dry native ocean patch reach its liquid plane.");
      refuse({17.5f, 33.5f, 0.75f, 0.5f}, shoreline);
      refuse({1.f, 80.f, 1.25f, 1.f}, apron);

      constexpr BrushStroke cross_chunks{32.f, 88.f, 8.f, -3.f};
      auto const first = applyBrush(native_root, cross_chunks, layout);
      require(first.copied_vertices > static_cast<std::size_t>(std::count(first.touched.begin(), first.touched.end(), true)),
              "The wide brush did not test duplicated vertices shared by MCNKs.");
      auto const first_save = checkBrushSave(native_root, native_lod, first);
      require(TerrainLodUpdater::update(first.root, first_save, first.root, nullptr, false, true) == first_save,
              "Reopening after a wide brush changed the saved bytes without an edit.");
      auto const second = applyBrush(first.root, cross_chunks, layout);
      auto const second_save = checkBrushSave(first.root, first_save, second);
      auto const undo = TerrainLodUpdater::update(second.root, second_save, first.root, nullptr, false, true);
      auto const saved_samples = body_offset(first_save, "MLVH"), undone_samples = body_offset(undo, "MLVH");
      require(std::equal(first_save.begin() + saved_samples, first_save.begin() + saved_samples + native_grid_vertices * 4,
                         undo.begin() + undone_samples)
           && nonTerrainLod(undo) == nonTerrainLod(native_lod),
              "Undo failed to restore the previous grid or preserve native liquid bytes.");
    }
    else if (tile == "31_27")
    {
      accept({28.5f, 67.5f, 4.25f, -1.f});
      accept({28.5f, 67.5f, 3.5f, 0.55f, FixtureBrush::Flatten, 34.f});
      accept({28.5f, 67.5f, 4.5f, 0.6f, FixtureBrush::Blur});
      auto drag = applyBrush(native_root, {29.5f, 67.5f, 2.25f, 0.35f}, layout);
      for (auto const x : {31.f, 32.5f})
      {
        auto next = applyBrush(drag.root, {x, 68.5f, 2.25f, 0.35f}, layout);
        for (std::size_t i = 0; i < native_grid_vertices; ++i)
          drag.touched[i] = drag.touched[i] || next.touched[i];
        drag.root.swap(next.root);
      }
      checkBrushSave(native_root, native_lod, drag);
      refuse({109.5f, 26.5f, 1.1f, 2.f}, shoreline);
      refuse({117.5f, 44.5f, 1.1f, -1.f}, shoreline);
    }
    else if (tile == "31_30")
    {
      accept({94.5f, 60.5f, 1.25f, 1.f});
      accept({94.5f, 60.5f, 2.5f, -1.f}); // Coarse-LOD corner contact only.
      refuse({94.5f, 60.5f, 4.5f, 2.f}, shoreline);
    }
    else if (tile == "33_49")
    {
      accept({20.5f, 70.5f, 4.f, 1.f});
      accept({106.5f, 82.5f, 3.f, 1.f}); // Dry beside the sloping river.
      refuse({117.5f, 65.5f, 1.25f, 1.f}, shoreline);
      refuse({117.5f, 65.5f, 1.25f, -1.f}, shoreline);
    }
  }

  double fixtureLodHeight(Bytes const& lod_bytes, unsigned level, double x, double y,
                          Bytes const* change_from = nullptr)
  {
    auto const heights = body_offset(lod_bytes, "MLVH");
    auto const reference = change_from ? body_offset(*change_from, "MLVH") : 0;
    auto const ranges = body_offset(lod_bytes, "MLLL") + level * 20;
    auto const indices = body_offset(lod_bytes, "MLVI");
    auto const start = get(lod_bytes, ranges + 4), count = get(lod_bytes, ranges + 8);
    require(count % 3 == 0 && (std::size_t{start} + count) * 2 <= get(lod_bytes, indices - 4),
            "Malformed wet-fixture terrain triangle range.");
    using Point = std::array<double, 2>;
    auto const cross = [](Point a, Point b, Point c)
    {
      return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    };
    std::optional<double> result;
    for (std::size_t row = start, end = std::size_t{start} + count; row < end; row += 3)
    {
      std::array<Point, 3> points{};
      std::array<double, 3> elevation{};
      for (unsigned vertex = 0; vertex < 3; ++vertex)
      {
        auto const index = indices + 2 * (row + vertex);
        auto const id = unsigned(lod_bytes.at(index)) | (unsigned(lod_bytes.at(index + 1)) << 8);
        require(id < native_grid_vertices, "A terrain triangle references a skirt sample.");
        elevation[vertex] = fixtureFloat(lod_bytes, heights + 4 * id);
        if (change_from) elevation[vertex] -= fixtureFloat(*change_from, reference + 4 * id);
        auto const center = id >= 129 * 129;
        auto const base = center ? id - 129 * 129 : id;
        auto const stride = center ? 128u : 129u;
        auto const shift = center ? 0.5 : 0.;
        points[vertex] = {base % stride + shift, base / stride + shift};
      }
      auto const area = cross(points[0], points[1], points[2]);
      if (area == 0.) continue;
      Point const target{x, y};
      auto const a = cross(points[1], points[2], target) / area;
      auto const b = cross(points[2], points[0], target) / area;
      auto const c = cross(points[0], points[1], target) / area;
      if (a < 0. || b < 0. || c < 0.) continue;
      auto const z = a * elevation[0] + b * elevation[1] + c * elevation[2];
      require(!result || std::abs(*result - z) <= 1e-7, "The lake floor has overlapping LOD faces at the probe.");
      result = z;
    }
    require(result.has_value(), "The lake floor probe is missing its terrain face.");
    return *result;
  }

  void windowsStrokeFixture(Bytes const& native_root, Bytes const& native_lod, std::istream& capture)
  {
    using Noggit::Formats::ADT::ForeverTerrainDiagnostic::replay;
    auto const edited = replay(native_root, native_lod, capture);
    auto const inspection = TerrainLodUpdater::inspectReference(native_root, native_lod);
    require(inspection.usable && inspection.unique_layout == TerrainLodLayout::YOuterZeroCorner,
            "The captured Windows stroke requires stock Azeroth 32,26 terrain alignment.");

    // Match the physical native grid. Outer vertices shared by MCNKs belong
    // to the chunk to the right/bottom (with the last tile edge clamped).
    using Heights = std::array<std::uint32_t, 2>;
    std::vector<std::optional<Heights>> edits(native_grid_vertices);
    std::vector<std::size_t> anchor_copies;
    unsigned encoded = 0, affected_chunks = 0;
    for (auto const& chunk : fixtureChunks(native_root, 0, native_root.size()))
    {
      if (chunk.tag != "MCNK") continue;
      auto const cx = get(native_root, chunk.body + 4), cy = get(native_root, chunk.body + 8);
      auto const base = fixtureFloat(native_root, chunk.body + 112);
      require(get(native_root, chunk.body + 112) == get(edited, chunk.body + 112),
              "The live capture had no changed chunk height bases.");
      auto const chunk_before = encoded;
      for (auto const& part : fixtureChunks(native_root, chunk.body + 128, chunk.body + chunk.size))
      {
        if (part.tag != "MCVT") continue;
        for (unsigned row = 0, vertex = 0; row < 17; ++row)
          for (unsigned column = 0; column < (row % 2 ? 8 : 9); ++column, ++vertex)
          {
            auto const offset = part.body + vertex * 4;
            if (get(native_root, offset) == get(edited, offset)) continue;
            ++encoded;
            auto const before = base + fixtureFloat(native_root, offset);
            auto const after = base + fixtureFloat(edited, offset);
            require(before != after, "The Windows capture had no encoding-only height changes.");
            auto const x = cx * 16 + 2 * column + (row % 2), y = cy * 16 + row;
            if (x == 64 && y == 192) anchor_copies.push_back(offset);
            if (cx != std::min(x / 16, 15u) || cy != std::min(y / 16, 15u)) continue;
            edits[brushLodIndex(x, y, *inspection.unique_layout)] = Heights{
              std::bit_cast<std::uint32_t>(before), std::bit_cast<std::uint32_t>(after)};
          }
      }
      affected_chunks += encoded != chunk_before;
    }
    require(encoded == 276 && affected_chunks == 6 && anchor_copies.size() == 4
         && std::count_if(edits.begin(), edits.end(), [](auto const& sample) { return sample.has_value(); }) == 245,
            "The capture did not reproduce all 276 recorded heights across six MCNKs and 245 physical positions.");

    // These two visibly wet LOD0 lake cells were displaced by the original
    // unconstrained rebuild, even though its literal liquid chunks survived.
    constexpr std::array lake_probes{std::array{31.5, 116.5, 18.78675079345703},
                                     std::array{33.5, 118.5, 18.806665688753128}};
    for (auto const& [x, y, elevation] : lake_probes)
    {
      auto const water = fixtureWater(native_root, static_cast<unsigned>(x), static_cast<unsigned>(y));
      require(water && water->base_height > elevation
           && std::abs(fixtureLodHeight(native_lod, 0, x, y) - elevation) <= 1e-7,
              "The Windows stroke's native lake floor controls do not match the fixture.");
    }

    auto const native_samples = body_offset(native_lod, "MLVH");
    constexpr std::size_t retained_anchor = 96 * 129 + 32;
    require(edits[retained_anchor].has_value(), "The Windows capture no longer edits the known shared coarse anchor.");
    const auto anchor_stock = get(native_lod, native_samples + 4 * retained_anchor);
    const auto anchor_delta = std::bit_cast<float>((*edits[retained_anchor])[1]) - std::bit_cast<float>(anchor_stock);
    require(std::abs(anchor_delta - 0.028167724609375) <= 1e-10,
            "The retained coarse sample has a different captured elevation delta.");
    auto check_saved = [&](Bytes const& lod_bytes, bool undone)
    {
      auto const samples = body_offset(lod_bytes, "MLVH");
      for (std::size_t i = 0; i < edits.size(); ++i)
      {
        auto const expected = edits[i] && i != retained_anchor
          ? (*edits[i])[undone ? 0 : 1] : get(native_lod, native_samples + 4 * i);
        require(get(lod_bytes, samples + 4 * i) == expected,
                "The Windows stroke lost a recorded LOD height or altered an untouched native sample.");
      }
      require(nonTerrainLod(lod_bytes) == nonTerrainLod(native_lod),
              "The Windows stroke changed native liquid or opaque LOD data.");
      for (auto const& [x, y, elevation] : lake_probes)
        require(std::abs(fixtureLodHeight(lod_bytes, 0, x, y) - elevation) <= 1e-7,
                "The Windows stroke displaced the stock wet lake floor.");
      check_bounds(lod_bytes);
    };
    std::string diagnostics;
    auto const saved = TerrainLodUpdater::update(native_root, native_lod, edited, &diagnostics, false, true);
    check_saved(saved, false);
    auto const old_parts = bodies(native_lod), saved_parts = bodies(saved);
    auto const& old_heights = old_parts.at("MLVH");
    auto const& saved_heights = saved_parts.at("MLVH");
    require(old_parts.at("MLSI") == saved_parts.at("MLSI")
         && std::equal(old_heights.begin() + native_grid_vertices * 4, old_heights.end(),
                       saved_heights.begin() + native_grid_vertices * 4, saved_heights.end()),
            "The inland stroke changed native skirt vertices.");
    auto const& old_indices = old_parts.at("MLVI");
    auto const& saved_indices = saved_parts.at("MLVI");
    std::size_t added_triangles = 0;
    for (unsigned level = 0; level < 4; ++level)
    {
      auto const& source = old_parts.at("MLLL"), &updated = saved_parts.at("MLLL");
      auto const header = level * 20;
      auto const old_count = get(source, header + 8), new_count = get(updated, header + 8);
      require(new_count >= old_count && new_count % 3 == 0 && new_count / 3 <= 65536,
              "The constrained stroke produced an invalid terrain triangle count.");
      added_triangles += (new_count - old_count) / 3;
      auto const skirt_count = get(source, header + 12);
      require(skirt_count == get(updated, header + 12), "The inland stroke changed the native skirt triangle count.");
      if (skirt_count)
      {
        auto const from = get(source, header + 16) * 2, to = get(updated, header + 16) * 2;
        require(std::size_t{from} + skirt_count * 2 <= old_indices.size()
             && std::size_t{to} + skirt_count * 2 <= saved_indices.size()
             && std::equal(old_indices.begin() + from, old_indices.begin() + from + skirt_count * 2,
                           saved_indices.begin() + to), "The inland stroke changed native skirt triangles.");
      }
    }
    require(added_triangles == 106, "The constrained stroke did not reproduce the verified local refinement.");
    constexpr std::string_view deviation_label = "maximum anchor deviation=";
    auto const deviation_pos = diagnostics.find(deviation_label);
    require(diagnostics.find("; constrained native LOD anchors=1;") != std::string::npos
         && deviation_pos != std::string::npos,
            "The Windows stroke must report exactly one retained coarse LOD anchor.");
    auto const deviation_start = deviation_pos + deviation_label.size();
    std::istringstream reported(diagnostics.substr(deviation_start, diagnostics.find(';', deviation_start) - deviation_start));
    double reported_deviation = 0.;
    std::string unit;
    require(bool(reported >> reported_deviation >> unit) && unit == "yards"
         && std::abs(reported_deviation - anchor_delta) <= 1e-9,
            "The Windows stroke reported an incorrect retained-anchor deviation.");
    constexpr std::array limits{8., 4., 2., 1.};
    for (unsigned level = 0; level < limits.size(); ++level)
    {
      auto const stored_anchor = fixtureLodHeight(saved, level, 32., 96.);
      auto const prior_anchor = fixtureLodHeight(native_lod, level, 32., 96.);
      require(std::abs(prior_anchor - stored_anchor) <= 1e-7,
              "Retaining the coarse vertex changed its visible supporting surface.");
      for (std::size_t i = 0; i < edits.size(); ++i)
      {
        if (!edits[i]) continue;
        auto const center = i >= 129 * 129;
        auto const grid = center ? i - 129 * 129 : i;
        auto const stride = center ? 128 : 129;
        auto const shift = center ? 0.5 : 0.;
        auto const target = double(std::bit_cast<float>((*edits[i])[1])) - fixtureFloat(native_lod, native_samples + 4 * i);
        auto const visible_delta = fixtureLodHeight(saved, level, grid % stride + shift, grid / stride + shift, &native_lod);
        require(std::abs(target - visible_delta) <= limits[level] + 1e-7,
                "The captured stroke exceeds a native LOD level's edit approximation tolerance.");
      }
    }
    require(TerrainLodUpdater::update(native_root, native_lod, edited, nullptr, false, true) == saved,
            "Replaying the exact Windows stroke produced different export bytes.");
    require(TerrainLodUpdater::update(edited, saved, edited, nullptr, false, true) == saved,
            "Reopening the saved Windows stroke changed bytes with no new edit.");
    auto const undone = TerrainLodUpdater::update(edited, saved, native_root, nullptr, false, true);
    check_saved(undone, true);
    auto const redone = TerrainLodUpdater::update(native_root, undone, edited, nullptr, false, true);
    check_saved(redone, false);

    auto excessive = edited;
    for (auto const offset : anchor_copies)
      putf(excessive, offset, fixtureFloat(edited, offset) + 2.f);
    checkTerrainRefusal(native_root, native_lod, excessive,
                        "Terrain LOD changes would reach native liquid coverage or its shoreline buffer.");
    auto isolated = native_root;
    for (auto const offset : anchor_copies)
      put(isolated, offset, get(edited, offset));
    checkTerrainRefusal(native_root, native_lod, isolated,
                        "Preserving native liquid would leave no authored height change in the terrain LOD.");
  }

  // Independently intersect the west-edge skirt triangles with a line at y.
  // In the projection onto that edge, intersections occur at triangle sides.
  std::optional<std::array<double, 2>> fixtureWestSkirtSpan(Bytes const& bytes, unsigned level, double y)
  {
    auto const heights = body_offset(bytes, "MLVH");
    auto const mapping = body_offset(bytes, "MLSI");
    auto const indices = body_offset(bytes, "MLVI");
    auto const range = body_offset(bytes, "MLLL") + level * 20;
    auto const count = get(bytes, range + 12), first = get(bytes, range + 16);
    require(count % 3 == 0 && (std::size_t{first} + count) * 2 <= get(bytes, indices - 4),
            "Invalid fixture skirt range");
    auto const at = [&bytes](std::size_t i) { return unsigned(bytes.at(i)) | (unsigned(bytes.at(i + 1)) << 8); };
    struct Point { unsigned x, y; double z; };
    std::optional<std::array<double, 2>> span;
    auto const include = [&span](double z) {
      if (span) *span = {std::min((*span)[0], z), std::max((*span)[1], z)};
      else span = {z, z};
    };
    for (std::size_t face = first; face < std::size_t{first} + count; face += 3)
    {
      std::array<Point, 3> points{};
      for (unsigned corner = 0; corner < 3; ++corner)
      {
        auto const id = at(indices + 2 * (face + corner));
        require(4 * id < get(bytes, heights - 4), "Fixture skirt points outside MLVH");
        if (id >= native_grid_vertices)
          require(2 * (id - native_grid_vertices) < get(bytes, mapping - 4), "Fixture skirt points outside MLSI");
        auto const top = id < native_grid_vertices ? id : at(mapping + 2 * (id - native_grid_vertices));
        points[corner] = {top % 129, top / 129, fixtureFloat(bytes, heights + 4 * id)};
        if (top >= 129 * 129) points[corner].x = 1; // An interior sample is outside the west edge.
      }
      if (std::ranges::any_of(points, [](Point p) { return p.x != 0; })) continue;
      for (unsigned edge = 0; edge < 3; ++edge)
      {
        auto const a = points[edge], b = points[(edge + 1) % 3];
        if (y < std::min(a.y, b.y) || y > std::max(a.y, b.y)) continue;
        if (a.y == b.y)
        {
          include(a.z);
          include(b.z);
        }
        else include(a.z + (b.z - a.z) * ((y - a.y) / (double(b.y) - a.y)));
      }
    }
    return span;
  }

  void windowsSkirtStrokeFixture(Bytes const& native_root, Bytes const& native_lod, std::istream& capture)
  {
    namespace Diagnostic = Noggit::Formats::ADT::ForeverTerrainDiagnostic;
    auto const edited = Diagnostic::replay(native_root, native_lod, capture);
    auto const alignment = TerrainLodUpdater::inspectReference(native_root, native_lod).unique_layout;
    require(alignment == TerrainLodLayout::YOuterZeroCorner, "The exact skirt stroke requires stock 32,26 alignment");

    std::map<std::size_t, std::array<float, 2>> authored;
    unsigned height_changes = 0, relative_changes = 0, encoding_changes = 0, rebases = 0;
    for (auto const& chunk : fixtureChunks(native_root, 0, native_root.size()))
    {
      if (chunk.tag != "MCNK") continue;
      auto const cx = get(native_root, chunk.body + 4), cy = get(native_root, chunk.body + 8);
      auto const before_base = fixtureFloat(native_root, chunk.body + 112);
      auto const after_base = fixtureFloat(edited, chunk.body + 112);
      rebases += get(native_root, chunk.body + 112) != get(edited, chunk.body + 112);
      for (auto const& part : fixtureChunks(native_root, chunk.body + 128, chunk.body + chunk.size))
      {
        if (part.tag != "MCVT") continue;
        for (unsigned row = 0, v = 0; row < 17; ++row)
          for (unsigned col = 0; col < (row % 2 ? 8 : 9); ++col, ++v)
          {
            auto const offset = part.body + v * 4;
            auto const before = before_base + fixtureFloat(native_root, offset);
            auto const after = after_base + fixtureFloat(edited, offset);
            auto const changed_offset = get(native_root, offset) != get(edited, offset);
            relative_changes += changed_offset;
            encoding_changes += changed_offset && before == after;
            if (before == after) continue;
            ++height_changes;
            auto const index = brushLodIndex(cx * 16 + 2 * col + (row % 2), cy * 16 + row, *alignment);
            auto const [it, inserted] = authored.emplace(index, std::array{before, after});
            require(inserted || (it->second[0] == before && it->second[1] == after),
                    "Duplicate authored heights disagree in the exact skirt capture");
          }
      }
    }
    require(height_changes == 198 && relative_changes == 316 && encoding_changes == 118 && rebases == 2
         && authored.size() == 178, "The skirt fixture did not reconstruct all captured native height records");
    auto check_copies = [&](unsigned y, float original, float expected) {
      auto const old = fixtureCornerCopies(native_root, 0, y), updated = fixtureCornerCopies(edited, 0, y);
      require(old.size() == 2 && updated.size() == 2, "Expected both native copies of the boundary vertex");
      for (auto const copy : old)
        require(copy.base + fixtureFloat(native_root, copy.offset) == original, "Wrong captured prior boundary height");
      for (auto const copy : updated)
        require(copy.base + fixtureFloat(edited, copy.offset) == expected, "The captured boundary heights differ");
    };
    check_copies(88, 29.58308219909668f, 58.62283706665039f);
    check_copies(96, 31.186092376708984f, 31.270803451538086f);

    using Noggit::Formats::ADT::ForeverTerrainSeam::detail::Point;
    using Noggit::Formats::ADT::ForeverTerrainSeam::detail::contains_projection;
    constexpr std::array stock_skirt{Point{0, 192}, Point{0, 192}, Point{0, 256}};
    for (unsigned row = 86; row <= 93; ++row)
      require(!contains_projection(stock_skirt, Point{0, 2 * row}),
              "The skirt diagnostic included collinear terrain beyond the actual projected segment");
    require(contains_projection(stock_skirt, Point{0, 192}) && contains_projection(stock_skirt, Point{0, 254})
         && contains_projection(stock_skirt, Point{0, 256}) && !contains_projection(stock_skirt, Point{2, 254}),
            "The skirt diagnostic did not include its exact segment and endpoints");

    auto const root_neighbors = TerrainLodUpdater::changedApronNeighbors(native_root, edited);
    require(std::ranges::find(root_neighbors, std::array{-1, 0}) != root_neighbors.end(),
            "The exact capture must still schedule the western peer");
    std::string diagnostics;
    auto const build = [&](Bytes const& before, Bytes const& lod_before, Bytes const& after) {
      return TerrainLodUpdater::update(before, lod_before, after, &diagnostics, false, true, true);
    };
    using Noggit::Formats::ADT::TerrainLodAnchors;
    TerrainLodAnchors held;
    auto const saved = TerrainLodUpdater::update(native_root, native_lod, edited, &diagnostics, false, true, true,
                                                 nullptr, nullptr, &held);
    constexpr auto anchor = 96 * 129u;
    auto const old_samples = body_offset(native_lod, "MLVH");
    require(held == TerrainLodAnchors{{0, 192}} && diagnostics.find("constrained native LOD anchors=1;") != std::string::npos,
            "The exact skirt stroke must report its retained coarse anchor");
    auto check_saved = [&](Bytes const& candidate, bool undone) {
      require(nonTerrainLod(candidate) == nonTerrainLod(native_lod), "A skirt edit changed native liquid or opaque LOD data");
      auto const samples = body_offset(candidate, "MLVH");
      for (std::size_t i = 0; i < native_grid_vertices; ++i)
      {
        auto const edit = authored.find(i);
        // Undo restores the former ROOT height at each edited sample. In this
        // stock tile some original derived samples differ from their ROOT.
        auto const expected = i == anchor || edit == authored.end() ? get(native_lod, old_samples + 4 * i)
          : std::bit_cast<std::uint32_t>(edit->second[undone ? 0 : 1]);
        if (get(candidate, samples + 4 * i) != expected)
          throw std::runtime_error("The skirt stroke lost an unrelated or authored MLVH sample at index "
                                   + std::to_string(i) + (undone ? " on undo." : " on save."));
      }
      // Check both rails throughout the specific protected intervals of the
      // original regression. Stock LOD 3 deliberately has no skirt list.
      for (unsigned level = 0; level < 4; ++level)
        for (auto const y : {126., 126.5, 127., 127.5, 128.})
        {
          auto const before = fixtureWestSkirtSpan(native_lod, level, y);
          auto const after = fixtureWestSkirtSpan(candidate, level, y);
          require(before.has_value() == (level < 3) && after == before,
                  "The skirt stroke displaced a protected upper or lower rail");
          if (before)
            require((*before)[1] - (*before)[0] == 32., "The protected stock skirt spans a different vertical depth");
        }
      check_bounds(candidate);
    };
    check_saved(saved, false);
    constexpr std::array limits{8., 4., 2., 1.};
    for (unsigned level = 0; level < limits.size(); ++level)
      for (auto const& [index, heights] : authored)
      {
        auto const center = index >= 129 * 129;
        auto const grid = center ? index - 129 * 129 : index;
        auto const stride = center ? 128 : 129;
        auto const shift = center ? 0.5 : 0.;
        auto const expected = double(heights[1]) - fixtureFloat(native_lod, old_samples + 4 * index);
        auto const observed = fixtureLodHeight(saved, level, grid % stride + shift, grid / stride + shift, &native_lod);
        require(std::abs(expected - observed) <= limits[level] + 1e-7,
                "A skirt-constrained terrain face exceeds its original LOD approximation tolerance");
      }
    require(build(native_root, native_lod, edited) == saved && build(edited, saved, edited) == saved,
            "The skirt stroke is not deterministic or the saved tile drifted without an edit");
    auto const undone = build(edited, saved, native_root);
    check_saved(undone, true);
    check_saved(build(native_root, undone, edited), false);

    auto const refusal = [](auto const& attempt) {
      try { attempt(); }
      catch (std::runtime_error const& error) { return std::string{error.what()}; }
      throw std::runtime_error("The excessive native LOD anchor unexpectedly passed validation");
    };
    auto const forced_report = refusal([&] {
      TerrainLodAnchors const excessive_force{{0, 180}}; // The center lift exceeds 42 yards.
      (void)TerrainLodUpdater::update(native_root, native_lod, edited, nullptr, false, true, true,
                                      nullptr, &excessive_force);
    });
    require(forced_report.find("exceeds the existing height error budget") != std::string::npos, forced_report.c_str());
    auto excessive = edited;
    for (auto const copy : fixtureCornerCopies(edited, 0, 96))
      putf(excessive, copy.offset, 33.270803451538086f - copy.base);
    auto const geometry_report = refusal([&] { (void)build(native_root, native_lod, excessive); });
    require(geometry_report.starts_with("Terrain LOD changes would reach native liquid coverage")
         && geometry_report.find("LOD 0 proposed triangle #12384(0,96)") != std::string::npos, geometry_report.c_str());
  }

  std::uint8_t fixtureRleValue(Bytes const& bytes, std::size_t cursor, std::size_t length, std::size_t index)
  {
    auto const end = cursor + length;
    require(end <= bytes.size(), "Fixture MLLD stream is out of bounds.");
    while (cursor < end)
    {
      require(end - cursor >= 2, "Fixture MLLD control is truncated.");
      auto const control = std::uint16_t(bytes[cursor]) * 256 + bytes[cursor + 1];
      cursor += 2;
      auto const count = static_cast<std::size_t>(control & 0x7FFFu);
      auto const stored = (control & 0x8000u) ? std::size_t{1} : count;
      require(count && stored <= end - cursor, "Invalid fixture MLLD run.");
      if (index < count)
        return bytes[cursor + (stored == 1 ? 0 : index)];
      index -= count;
      cursor += stored;
    }
    throw std::runtime_error("Fixture MLLD did not cover the tested cell.");
  }

  void checkNorthOceanDryCellEvidence(Bytes const& native_root, Bytes const& native_lod)
  {
    constexpr unsigned x = 17, y = 33;
    require(!fixtureWater(native_root, x, y) && !fixtureWater(native_root, x, y - 1)
         && fixtureWater(native_root, x, y - 2).has_value(),
            "Stock north-ocean shoreline no longer matches its test cells.");
    auto const mh2o_entry = body_offset(native_root, "MH2O") + ((y / 8) * 16 + (x / 8)) * 12;
    require(get(native_root, mh2o_entry + 8) == 0, "The reported dry MCNK gained native liquid attributes.");
    auto const sample = fixtureCellCenter(native_root, x, y);
    for (unsigned vertex : {0, 1, 9, 17, 18})
      require(sample.base + fixtureFloat(native_root, sample.offset + 4 * vertex - 36) > 0.f,
              "The reported dry cell contains stock terrain at or below sea level.");

    auto const malp = body_offset(native_lod, "MALP");
    require(get(native_lod, malp) == (38u << 24 | 128u << 16)
         && get(native_lod, malp + 4) == (42u << 16 | 1250u)
         && fixtureFloat(native_lod, malp + 16) == 0.f && fixtureFloat(native_lod, malp + 20) == 0.f,
            "Expected cell 17,33 to be inside the stock ocean's zero-height MALP rectangle.");

    constexpr auto cell = y * 128 + x;
    auto const mlld = body_offset(native_lod, "MLLD");
    auto const lengths = get(native_lod, mlld + 4);
    auto const depth_bytes = lengths & 0xFFFFu;
    require(fixtureRleValue(native_lod, mlld + 12, depth_bytes, cell) == 0
         && !(fixtureRleValue(native_lod, mlld + 12 + depth_bytes, lengths >> 16, cell / 8) & (1u << (cell % 8))),
            "The reported dry cell has stock depth or visibility in MLLD.");
    constexpr std::array distance{0xBC00u, 0xC000u, 0xC200u}; // Half-float -1, -2, and -3.
    auto const neighborhood = body_offset(native_lod, "MASD") + 8 * ((y + 1) * 132 + x + 1);
    for (unsigned dx : {0, 1, 2})
      for (unsigned dy : {0, 1, 2})
      {
        auto const raster = neighborhood + 8 * (dy * 132 + dx);
        require(get(native_lod, raster) == (0x42480000u | distance[dy]) && get(native_lod, raster + 4) == 0,
                "The reported dry cell's stock MASD neighborhood should encode distances -1/-2/-3 and zero depth.");
      }

    checkWetFixtureDryEdit(native_root, native_lod, x, y, 0.25f);
    checkWetFixtureDryEdit(native_root, native_lod, x, y, -0.25f);
    checkWetFixtureDryEdit(native_root, native_lod, x, y, 0.000005f);
    checkWetFixtureRefusal(native_root, native_lod, x, y, -4.f,
                            "Terrain edit in a dry native ocean patch reaches its liquid plane at cell");
    checkWetFixtureRefusal(native_root, native_lod, x, y - 1, 0.25f);

    auto lacking_dry_evidence = native_lod;
    // Keep the center and the other eight samples unchanged. The upper-left
    // sample lies outside the earlier forward-only 2x2 candidate.
    put(lacking_dry_evidence, neighborhood, 0x42480000);
    checkWetFixtureRefusal(native_root, lacking_dry_evidence, x, y, 0.25f);

    auto unverified_ocean_height = native_lod;
    putf(unverified_ocean_height, malp + 20, 1.f);
    checkWetFixtureRefusal(native_root, unverified_ocean_height, x, y, 0.25f);

    auto outer_vertex_edit = native_root;
    auto const southeast_corner = fixtureCellCenter(native_root, x + 1, y + 1).offset - 36;
    putf(outer_vertex_edit, southeast_corner, fixtureFloat(native_root, southeast_corner) + 1.f);
    auto const outer = TerrainLodUpdater::update(native_root, native_lod, outer_vertex_edit, nullptr, false, true);
    require(outer != native_lod && nonTerrainLod(outer) == nonTerrainLod(native_lod),
            "The above-plane corner edit did not preserve native liquid bytes.");
    auto const raised = TerrainLodUpdater::update(native_root, native_lod,
                                                  adjustFixtureCenter(native_root, x, y, 10.f), nullptr, false, true);
    require(raised != native_lod && nonTerrainLod(raised) == nonTerrainLod(native_lod),
            "A raised dry ocean vertex changed native liquid after refining its coarse terrain.");
  }

  void synthetic_wet_terrain_test()
  {
    constexpr unsigned wet_x = 96, wet_y = 96;
    constexpr unsigned layer_header = 256 * 12;
    constexpr std::size_t wet_cell = wet_y * 128 + wet_x;
    constexpr float water_surface = 45000.f;
    auto wet_root = root(false);
    Bytes mh2o(layer_header + 24);
    auto const chunk_header = ((wet_y / 8) * 16 + wet_x / 8) * 12;
    put(mh2o, chunk_header, layer_header);
    put(mh2o, chunk_header + 4, 1);
    put(mh2o, layer_header, 2); // LiquidType 2, explicit height/depth vertex format 0.
    putf(mh2o, layer_header + 4, water_surface);
    putf(mh2o, layer_header + 8, water_surface);
    mh2o[layer_header + 14] = mh2o[layer_header + 15] = 1;
    append(wet_root, "MH2O", mh2o);

    auto make_run = [](std::size_t size, std::size_t active, std::uint8_t nonzero)
    {
      auto fill = [](std::size_t count)
      {
        return Bytes{static_cast<std::uint8_t>(0x80 | (count >> 8)), static_cast<std::uint8_t>(count), 0};
      };
      auto result = fill(active);
      result.insert(result.end(), {0, 1, nonzero});
      auto const trailing = fill(size - active - 1);
      result.insert(result.end(), trailing.begin(), trailing.end());
      return result;
    };
    auto const depth = make_run(128 * 128, wet_cell, 80);
    auto const mask = make_run(128 * 128 / 8, wet_cell / 8, 1u << (wet_cell % 8));
    Bytes mlld(12);
    put(mlld, 0, 7);
    put(mlld, 4, static_cast<std::uint32_t>(depth.size() | (mask.size() << 16)));
    mlld.insert(mlld.end(), depth.begin(), depth.end());
    mlld.insert(mlld.end(), mask.begin(), mask.end());
    mlld.resize((mlld.size() + 3) & ~std::size_t{3});
    auto wet_mesh = [&](int step)
    {
      auto result = mesh_lod({}, 0, true, step);
      auto const header = body_offset(result, "MLHD");
      putf(result, header + 20, water_surface);
      putf(result, header + 24, water_surface);
      append(result, "MLLD", mlld);
      return result;
    };

    auto const wet_lod = wet_mesh(4);
    checkWetFixtureDryEdit(wet_root, wet_lod, 9, 9);
    checkWetFixtureRefusal(wet_root, wet_lod, wet_x, wet_y, 1.f);
    constexpr auto layout = TerrainLodLayout::YOuterZeroCorner;
    checkBrushSave(wet_root, wet_lod, applyBrush(wet_root, {9.5f, 9.5f, 2.f, 1.f}, layout));
    auto const edge_brush = applyBrush(wet_root, {95.5f, 96.5f, 1.1f, 1.f}, layout);
    checkTerrainRefusal(wet_root, wet_lod, edge_brush.root,
                        "Terrain edit intersects native liquid coverage or its shoreline buffer");
    // A dry near-field cell can still refine a far-LOD triangle spanning
    // water. The large edit forces refinement of its coarse 32x32 cell.
    checkWetFixtureRefusal(wet_root, wet_mesh(32), 110, 110, 4096.f,
                           "Terrain LOD changes would reach native liquid coverage or its shoreline buffer.");
  }

  void native_wet_fixture(std::filesystem::path const& directory, Noggit::Tests::WetTileFixture const& fixture)
  {
    auto const native_root = read(directory / fixture.rootName());
    auto const native_lod = read(directory / fixture.lodName());
    require(native_root.size() == fixture.root_size && native_lod.size() == fixture.lod_size,
            "Wet fixture sizes differ from stock Forever 1.60.1.71037.");
    require(get(native_root, body_offset(native_root, "MH2O") - 4) == fixture.mh2o_size
         && get(native_lod, body_offset(native_lod, "MLLD") - 4) == fixture.mlld_size
         && get(native_lod, body_offset(native_lod, "MALP") - 4) == fixture.malp_size
         && get(native_lod, body_offset(native_lod, "MASD") - 4) == 139392,
            "Wet fixture is missing its native liquid data.");
    require(Noggit::Formats::ADT::ForeverLiquid::hasApronRisk(native_lod),
            "The native wet LOD must guard edits along a neighboring tile's shared border.");
    require(TerrainLodUpdater::update(native_root, native_lod, native_root, nullptr, false, true) == native_lod,
            "No-edit wet-tile save changed native LOD bytes.");
    checkBrushStrokes(native_root, native_lod, fixture.tile);
    auto const [dry_x, dry_y] = fixture.dry_cell;
    require(!fixtureWater(native_root, dry_x, dry_y) && !fixtureWater(native_root, dry_x + 1, dry_y),
            "The dry fixture cells contain authored water.");
    checkWetFixtureDryEdit(native_root, native_lod, dry_x, dry_y);

    auto const [wet_x, wet_y] = fixture.water_cell;
    auto const wet = fixtureWater(native_root, wet_x, wet_y);
    auto const bed = fixtureTerrainHeight(native_root, wet_x, wet_y);
    require(wet && wet->type == fixture.water_type && wet->object == fixture.water_object && bed < wet->base_height,
            "The expected stock liquid layer no longer covers the tested water cell.");
    checkWetFixtureRefusal(native_root, native_lod, wet_x, wet_y, fixture.water_edit);
    if (fixture.tile == "32_26")
      checkNorthOceanDryCellEvidence(native_root, native_lod);
    if (fixture.tile != "31_27")
    {
      require(bed + fixture.water_edit < wet->base_height, "The regional edit should remain submerged.");
      return;
    }

    auto const underwater = fixtureWater(native_root, 117, 44);
    auto const underwater_height = fixtureTerrainHeight(native_root, 117, 44);
    require(underwater && !fixtureWater(native_root, 108, 26)
         && bed + fixture.water_edit > wet->base_height
         && underwater_height + 1.f < underwater->base_height,
            "Fixture edits no longer represent an exposed shoreline and submerged terrain.");
    checkWetFixtureRefusal(native_root, native_lod, 117, 44, 1.f); // Raises the bed without exposing the surface.
    checkWetFixtureRefusal(native_root, native_lod, 108, 26, 1.f); // Dry mask bit, immediately beside authored water.
    checkWetFixtureRefusal(native_root, native_lod, 1, 67, 1.f, "Terrain edit reaches the shared border of a native liquid tile");

    auto incomplete_coverage = native_lod;
    auto const malp = body_offset(incomplete_coverage, "MALP");
    incomplete_coverage.at(malp + 2) = incomplete_coverage.at(malp) + 1;
    checkWetFixtureRefusal(native_root, incomplete_coverage, 28, 67, 1.f,
                           "Forever MALP does not cover its active MH2O liquid");
  }
  void refinement_tests()
  {
    sparse_refinement_tests();
    auto make_root=[](bool peaks, bool rough=false) {
      auto b=root(false);
      for(int cy=0;cy<16;++cy) for(int cx=0;cx<16;++cx)
        for(int row=0,v=0;row<17;++row)
          for(int col=0;col<(row%2?8:9);++col,++v)
          {
            int x=cx*16+col*2+row%2,y=cy*16+row;
            float h=float(x+3*y);
            if(peaks)
              for(auto center:{std::array<int,2>{32,16},std::array<int,2>{128,16},std::array<int,2>{0,4}})
              {
                auto weight=std::max(0.f,1.f-float(std::abs(x-center[0])+std::abs(y-center[1]))/6.f);
                h+=40.f*weight*weight;
              }
            if(rough) h+=(x&1)?128.f:-128.f;
            putf(b,92+(cy*16+cx)*724+136+v*4,h);
          }
      return b;
    };
    auto before=make_root(false), current=make_root(true), original=mesh_lod({},0,true);
    auto hp=body_offset(original,"MLVH"), sp=body_offset(original,"MLSI"), header=body_offset(original,"MLHD");
    auto affine=[](unsigned i) {
      if(i<16641) return float(2*(i%129)+6*(i/129));
      i-=16641; return float(2*(i%128)+1+3*(2*(i/128)+1));
    };
    for(unsigned i=0;i<33025;++i) putf(original,hp+i*4,affine(i));
    for(unsigned i=0;i<2;++i)
    {
      auto base=unsigned(original[sp+i*2])|(unsigned(original[sp+i*2+1])<<8);
      putf(original,hp+(33025+i)*4,affine(base)-32);
    }
    putf(original,header+4,-32); putf(original,header+8,1024);
    require(TerrainLodUpdater::update(before,original,before)==original,"Unchanged mesh was refined");
    std::string diagnostics;
    auto result=TerrainLodUpdater::update(before,original,current,&diagnostics);
    check_mesh(result,{},false); check_bounds(result);
    auto parts=bodies(result), old=bodies(original);
    require(parts["MLVI"].size()>old["MLVI"].size(),"Changed coast was not refined");
    require(parts["MLSI"].size()>old["MLSI"].size(),"Refined border did not split its skirts");
    require(parts["TEST"]==old["TEST"],"Refinement modified an opaque chunk");
    require(TerrainLodUpdater::update(current,result,current)==result,"Refinement is not byte-idempotent");
    require(TerrainLodUpdater::update(current,result,current,nullptr,true)==result,
            "Repeated explicit refinement is not byte-idempotent");
    auto height_patched=original;
    std::copy_n(parts["MLVH"].begin(),old["MLVH"].size(),height_patched.begin()+hp);
    std::copy(parts["MLHD"].begin(),parts["MLHD"].end(),height_patched.begin()+header);
    require(TerrainLodUpdater::update(current,height_patched,current)==height_patched,
            "Ordinary save changed already coherent authored topology");
    require(TerrainLodUpdater::update(current,height_patched,current,nullptr,true)==result,
            "Explicit repair did not refine an already height-updated sparse mesh");
    require(diagnostics.find("height refinement added triangles=")!=std::string::npos,"Missing refinement diagnostic");
    auto real=[](Bytes const& bytes,std::size_t p) { auto bits=get(bytes,p);float f;std::memcpy(&f,&bits,4);return f; };
    auto point=[](unsigned i) -> std::array<int,2> {
      return i<16641?std::array<int,2>{int(i%129)*2,int(i/129)*2}
          :std::array<int,2>{int((i-16641)%128)*2+1,int((i-16641)/128)*2+1};
    };
    auto const& ix=parts["MLVI"];auto const& levels=parts["MLLL"];auto const& heights=parts["MLVH"];
    auto index=[&](std::size_t p){return unsigned(ix.at(p*2))|(unsigned(ix.at(p*2+1))<<8);};
    auto cross=[](auto a,auto b,auto p){return (b[0]-a[0])*(p[1]-a[1])-(b[1]-a[1])*(p[0]-a[0]);};
    for(unsigned level=0;level<4;++level)
    {
      constexpr double tolerances[]{8,4,2,1};
      auto start=get(levels,level*20+4),count=get(levels,level*20+8);
      require(count/3<=8192,"Adaptive fixture exceeded its triangle budget");
      for(unsigned i=start;i<start+count;i+=3)
      {
        auto a=point(index(i)),b=point(index(i+1)),c=point(index(i+2));
        for(int y=std::min({a[1],b[1],c[1]});y<=std::max({a[1],b[1],c[1]});++y)
          for(int x=std::min({a[0],b[0],c[0]});x<=std::max({a[0],b[0],c[0]});++x)
          {
            if((x&1)!=(y&1))continue;
            std::array<int,2> p{x,y};
            if(cross(a,b,p)>0||cross(b,c,p)>0||cross(c,a,p)>0)continue;
            auto wa=double(cross(b,c,p))/cross(a,b,c),wb=double(cross(c,a,p))/cross(a,b,c);
            unsigned sample=(x&1)?16641+(y/2)*128+x/2:(y/2)*129+x/2;
            auto error=std::abs(real(heights,sample*4)-(wa*real(heights,index(i)*4)+wb*real(heights,index(i+1)*4)+(1-wa-wb)*real(heights,index(i+2)*4)));
            require(error<=tolerances[level]+1e-4,"Refined mesh exceeds the height-error bound");
          }
      }
    }
    // Structural mixed-level checks. They bound sampled disagreement and check
    // actual skirt coverage; they do not emulate the client's LOD selection.
    auto surface=[&](unsigned node,std::array<int,2> p) {
      auto const& nodes=parts["MLND"];
      auto start=get(nodes,node*24), count=get(nodes,node*24+4);
      for(unsigned i=start;i<start+count;i+=3)
      {
        auto a=point(index(i)),b=point(index(i+1)),c=point(index(i+2));
        if(cross(a,b,p)>0||cross(b,c,p)>0||cross(c,a,p)>0)continue;
        auto wa=double(cross(b,c,p))/cross(a,b,c),wb=double(cross(c,a,p))/cross(a,b,c);
        return wa*real(heights,index(i)*4)+wb*real(heights,index(i+1)*4)+(1-wa-wb)*real(heights,index(i+2)*4);
      }
      throw std::runtime_error("Mixed-level boundary is not covered by its node");
    };
    // A level-1 node beside a level-2 node, on x=128 in half-cell units.
    double node_gap=0;
    for(int y=0;y<=64;y+=2)
      node_gap=std::max(node_gap,std::abs(surface(2,{128,y})-surface(6,{128,y})));
    require(node_gap>0.001&&node_gap<=6.0001,
            "Coarse/fine boundary must exercise different surfaces within their combined sampled error bound");
    auto skirt_span=[&](unsigned level,int y) {
      double low=std::numeric_limits<double>::infinity(),high=-low;
      auto base=[&](unsigned v) {
        if(v<33025)return v;
        auto p=(v-33025)*2;
        return unsigned(parts["MLSI"].at(p))|(unsigned(parts["MLSI"].at(p+1))<<8);
      };
      auto start=get(levels,level*20+16),count=get(levels,level*20+12);
      for(unsigned i=start;i<start+count;i+=3)
        for(unsigned e=0;e<3;++e)
        {
          auto av=index(i+e),bv=index(i+(e+1)%3);
          auto a=point(base(av)),b=point(base(bv));
          if(a[0]||b[0]||y<std::min(a[1],b[1])||y>std::max(a[1],b[1]))continue;
          auto add=[&](double h){low=std::min(low,h);high=std::max(high,h);};
          if(a[1]==b[1]) { add(real(heights,av*4));add(real(heights,bv*4)); }
          else { auto t=double(y-a[1])/(b[1]-a[1]);add((1-t)*real(heights,av*4)+t*real(heights,bv*4)); }
        }
      require(std::isfinite(low)&&std::isfinite(high),"Mixed-level border has a gap in its skirts");
      return std::array<double,2>{low,high};
    };
    double border_gap=0;
    for(int y=0;y<=8;y+=2)
    {
      auto coarse=surface(0,{0,y}),fine=surface(21,{0,y});
      auto a=skirt_span(0,y),b=skirt_span(3,y);
      border_gap=std::max(border_gap,std::abs(coarse-fine));
      require(std::abs(a[1]-coarse)<1e-4&&std::abs(b[1]-fine)<1e-4,
              "Split skirt no longer follows its terrain edge");
      auto const& higher=coarse>=fine?a:b;
      auto lower=std::min(coarse,fine);
      require(higher[0]<=lower+1e-4&&higher[1]>=lower-1e-4,
              "Skirt does not cover the sampled coarse/fine border height difference");
    }
    require(border_gap>0.001,"Skirt fixture did not exercise different coarse/fine border heights");
    bool bounded=false;
    try { (void)TerrainLodUpdater::update(before,original,make_root(false,true)); }
    catch(std::runtime_error const& e) { bounded=std::string(e.what()).find("refinement triangle budget")!=std::string::npos; }
    require(bounded,"Excessive refinement did not fail at its triangle budget");
  }
  void hole_tests()
  {
    HoleCells old{};
    for(int y=12;y<20;++y) for(int x=12;x<20;++x) old[y*128+x]=true;
    for(int y=40;y<44;++y) for(int x=40;x<44;++x) old[y*128+x]=true;
    auto after=old;
    for(int y=12;y<20;++y) for(int x=12;x<20;++x) after[y*128+x]=false;
    // A partially closed hole, including a node border, remains open here.
    after[16*128+16]=true;
    for(int layout=0;layout<4;++layout)
    {
      auto before=with_holes(root(false),old,layout), current=with_holes(root(false),after,layout);
      auto original=mesh_lod(old,layout);
      require(TerrainLodUpdater::update(before,original,before)==original,"Unchanged mesh was rewritten");
      auto result=TerrainLodUpdater::update(before,original,current);
      check_bounds(result);
      check_mesh(result,after);
      require(TerrainLodUpdater::update(current,result,current)==result,"Hole repair is not idempotent");
      require(TerrainLodUpdater::update(current,original,current)==result,"Previously saved stale mesh was not repaired");
      auto a=bodies(original),b=bodies(result);
      require(a["MLSI"]==b["MLSI"] && a["MLVH"]==b["MLVH"] && a["TEST"]==b["TEST"],
        "Hole repair changed height/skirt/unknown data");
      auto broken=original; auto cs=bodies(broken);
      // MLVI is the final chunk in this fixture.
      put(broken,broken.size()-cs["MLVI"].size()-4,0xffffffff);
      rejects([&]{(void)TerrainLodUpdater::update(before,broken,current);});
    }
    HoleCells border{};
    for(int y=0;y<16;++y) for(int x=0;x<16;++x) border[y*128+x]=true;
    auto before=with_holes(root(false),border), current=root(false);
    auto original=mesh_lod(border);
    auto result=TerrainLodUpdater::update(before,original,current);
    check_bounds(result);
    check_mesh(result,{});
    auto data=bodies(result);
    require(data["MLVH"].size()>bodies(original)["MLVH"].size(),"Missing new tile-border skirts");
    require(data["MLSI"].size()/2==data["MLVH"].size()/4-33025,"Skirt/height count mismatch");
    for(std::size_t i=0;i<data["MLSI"].size()/2;++i)
    {
      auto base=unsigned(data["MLSI"][i*2])|(unsigned(data["MLSI"][i*2+1])<<8);
      float top,bottom;
      auto bits=get(data["MLVH"],base*4); std::memcpy(&top,&bits,4);
      bits=get(data["MLVH"],(33025+i)*4); std::memcpy(&bottom,&bits,4);
      require(bottom==top-32,"New skirt height does not follow ROOT");
    }
    require(TerrainLodUpdater::update(current,result,current)==result,"Tile-border repair is not idempotent");
    HoleCells node_edge{};
    for(int y=4;y<8;++y) for(int x=12;x<16;++x) node_edge[y*128+x]=true;
    auto joined=TerrainLodUpdater::update(with_holes(root(false),node_edge),mesh_lod(node_edge),root(false));
    check_mesh(joined,{});
  }
  // Construct a supported height-only edit from real inputs. Keep the original
  // topology/liquids, replacing only each chunk's base height and MCVT.
  Bytes height_only(Bytes original, Bytes const& edited)
  {
    auto get = [](Bytes const& b, std::size_t p) {
      return std::uint32_t(b.at(p)) | (std::uint32_t(b.at(p + 1)) << 8)
        | (std::uint32_t(b.at(p + 2)) << 16) | (std::uint32_t(b.at(p + 3)) << 24);
    };
    auto find = [&](Bytes const& b, std::size_t begin, std::size_t end, char const* reversed) {
      std::vector<std::size_t> offsets;
      while (begin < end)
      {
        require(end - begin >= 8, "Truncated test input.");
        auto size = get(b, begin + 4);
        require(size <= end - begin - 8, "Invalid test input chunk.");
        if (std::memcmp(b.data() + begin, reversed, 4) == 0) offsets.push_back(begin + 8);
        begin += 8 + size;
      }
      return offsets;
    };
    auto a = find(original, 0, original.size(), "KNCM"), b = find(edited, 0, edited.size(), "KNCM");
    require(a.size() == 256 && b.size() == 256, "Invalid real MCNK count.");
    for (std::size_t i = 0; i < a.size(); ++i)
    {
      auto av = find(original, a[i] + 128, a[i] + get(original, a[i] - 4), "TVCM");
      auto bv = find(edited, b[i] + 128, b[i] + get(edited, b[i] - 4), "TVCM");
      require(av.size() == 1 && bv.size() == 1, "Invalid real MCVT count.");
      require(get(original, av[0] - 4) == 580 && get(edited, bv[0] - 4) == 580, "Invalid MCVT size.");
      std::copy_n(edited.begin() + b[i] + 112, 4, original.begin() + a[i] + 112);
      std::copy_n(edited.begin() + bv[0], 580, original.begin() + av[0]);
    }
    return original;
  }
}

namespace
{
  void check_cut_surface(Bytes const& data, HoleCells const& holes)
  {
    check_mesh(data, holes, false);
    auto const parts = bodies(data);
    auto const& indices = parts.at("MLVI");
    auto const& levels = parts.at("MLLL");
    using Point = std::array<double, 2>;
    using Polygon = std::vector<Point>;
    auto index = [&](std::size_t i) { return unsigned(indices.at(i*2)) | (unsigned(indices.at(i*2+1)) << 8); };
    auto point = [](unsigned v) -> Point {
      require(v < 33025, "Cut terrain references a skirt vertex");
      return v < 16641 ? Point{double(v%129)*2, double(v/129)*2}
        : Point{double((v-16641)%128)*2+1, double((v-16641)/128)*2+1};
    };
    auto cross = [](Point a, Point b, Point p) {
      return (b[0]-a[0])*(p[1]-a[1])-(b[1]-a[1])*(p[0]-a[0]);
    };
    // Independent polygon clipping measures area, including intersections that
    // miss cell centres. The production cut uses separating axes instead.
    auto clip = [&](Polygon const& polygon, Point a, Point b) {
      Polygon output;
      if (polygon.empty()) return output;
      auto previous = polygon.back();
      auto d = cross(a, b, previous);
      for (auto p : polygon)
      {
        auto next = cross(a, b, p);
        if ((d <= 0) != (next <= 0))
        {
          auto t = d/(d-next);
          output.push_back({previous[0]+t*(p[0]-previous[0]), previous[1]+t*(p[1]-previous[1])});
        }
        if (next <= 0) output.push_back(p);
        previous = p; d = next;
      }
      return output;
    };
    auto area = [](Polygon const& polygon) {
      double value = 0;
      for (std::size_t i=0; i<polygon.size(); ++i)
      {
        auto a=polygon[i], b=polygon[(i+1)%polygon.size()];
        value += a[0]*b[1]-a[1]*b[0];
      }
      return std::abs(value)*0.5;
    };
    for (unsigned level=0; level<4; ++level)
    {
      std::vector<std::vector<Polygon>> cells(128*128);
      std::map<std::pair<unsigned,unsigned>, unsigned> edges;
      auto start=get(levels,level*20+4), count=get(levels,level*20+8);
      for (unsigned i=start; i<start+count; i+=3)
      {
        Polygon triangle{point(index(i)),point(index(i+1)),point(index(i+2))};
        for (unsigned e=0; e<3; ++e) ++edges[std::minmax(index(i+e),index(i+(e+1)%3))];
        int xmin=int(std::min({triangle[0][0],triangle[1][0],triangle[2][0]})/2);
        int xmax=int(std::ceil(std::max({triangle[0][0],triangle[1][0],triangle[2][0]})/2));
        int ymin=int(std::min({triangle[0][1],triangle[1][1],triangle[2][1]})/2);
        int ymax=int(std::ceil(std::max({triangle[0][1],triangle[1][1],triangle[2][1]})/2));
        for (int y=ymin; y<ymax; ++y) for (int x=xmin; x<xmax; ++x)
        {
          Point a{double(x*2),double(y*2)}, b{double(x*2),double(y*2+2)},
            c{double(x*2+2),double(y*2+2)}, d{double(x*2+2),double(y*2)};
          auto piece=clip(clip(clip(clip(triangle,a,b),b,c),c,d),d,a);
          if (area(piece)<=1e-8) continue;
          auto& existing=cells[y*128+x];
          for (auto const& other:existing)
          {
            auto overlap=piece;
            for (std::size_t e=0; e<other.size(); ++e)
              overlap=clip(overlap,other[e],other[(e+1)%other.size()]);
            require(area(overlap)<=1e-8,"Cut mesh contains positive-area triangle overlap");
          }
          existing.push_back(std::move(piece));
        }
      }
      for (unsigned i=0; i<cells.size(); ++i)
      {
        double covered=0;
        for (auto const& p:cells[i]) covered+=area(p);
        require(std::abs(covered-(holes[i]?0.:4.))<1e-8,
          "Cut mesh crosses an active hole or leaves solid cell area uncovered");
      }
      for (auto const& [edge, uses]:edges)
      {
        require(uses<=2,"Cut mesh has a non-manifold edge");
        if (uses==2) continue;
        auto a=point(edge.first), b=point(edge.second);
        bool horizontal=a[1]==b[1], vertical=a[0]==b[0];
        require(horizontal || vertical,"Cut mesh has an unmatched diagonal edge");
        int fixed=int(horizontal?a[1]:a[0]);
        if (fixed==0 || fixed==256) continue;
        require(fixed%2==0,"Cut boundary is not on the cell grid");
        int lo=int(horizontal?std::min(a[0],b[0]):std::min(a[1],b[1]));
        int hi=int(horizontal?std::max(a[0],b[0]):std::max(a[1],b[1]));
        for (int t=lo/2; t<hi/2; ++t)
        {
          int x=horizontal?t:fixed/2, y=horizontal?fixed/2:t;
          require(holes[y*128+x] != holes[(y-(horizontal?1:0))*128+x-(vertical?1:0)],
            "Cut mesh has a T-junction or an unmatched solid edge");
        }
      }
      // The original fixture has a complete skirt along x=0, y=0..4 cells.
      // Its solid intervals must survive, while the newly opened interval is gone.
      std::array<unsigned,4> skirt_coverage{};
      auto skirt_start=get(levels,level*20+16), skirt_count=get(levels,level*20+12);
      for (unsigned i=skirt_start; i<skirt_start+skirt_count; i+=3)
      {
        std::vector<unsigned> top;
        for (unsigned e=0;e<3;++e) if (index(i+e)<33025) top.push_back(index(i+e));
        if (top.size()!=2) continue;
        auto a=point(top[0]),b=point(top[1]);
        if (a[0] || b[0]) continue;
        for (int y=0;y<4;++y)
          if (std::min(a[1],b[1])<y*2+1 && std::max(a[1],b[1])>y*2+1) ++skirt_coverage[y];
      }
      for (unsigned y=0;y<4;++y)
        require(skirt_coverage[y]==(holes[y*128]?0u:1u),"Perimeter skirt bridges a hole or lost a solid interval");
    }
  }

  void hole_cut_tests()
  {
    HoleCells holes{};
    for (auto p : {std::array<int,2>{9,11}, {15,15}, {16,15}, {15,16}, {16,16},
                   {31,7}, {32,7}, {63,63}, {64,63}, {63,64}, {64,64}, {0,1}, {127,127}})
      holes[p[1]*128+p[0]]=true;
    for (int layout=0;layout<4;++layout)
    {
      auto before=root(false), current=with_holes(before,holes,layout);
      auto original=mesh_lod({},layout,true);
      auto result=TerrainLodUpdater::update(before,original,current);
      check_bounds(result);
      check_cut_surface(result,holes);
      require(bodies(result).at("TEST")==bodies(original).at("TEST"),"Hole cut changed opaque bytes");
      require(TerrainLodUpdater::update(current,result,current)==result,"Hole cut is not byte-idempotent");
    }
  }
}

int main(int argc, char** argv)
{
  try
  {
    if (argc > 1 && std::string_view{argv[1]} == "--replay-border")
    {
      require(argc == 10,
        "Usage: terrain_lod_updater --replay-border ROOT LOD SNAPSHOT NEIGHBOR_ROOT NEIGHBOR_LOD NEIGHBOR_SNAPSHOT DX DZ");
      auto direction = [](std::string_view text) {
        if (text == "-1") return -1;
        if (text == "0") return 0;
        if (text == "1") return 1;
        throw std::runtime_error("Expected a border direction component of -1, 0, or 1.");
      };
      int const dx = direction(argv[8]), dz = direction(argv[9]);
      using Noggit::Formats::ADT::TerrainLodAnchors;
      auto const original = std::array{read(argv[2]), read(argv[5])};
      auto const lod = std::array{read(argv[3]), read(argv[6])};
      namespace Diagnostic = Noggit::Formats::ADT::ForeverTerrainDiagnostic;
      std::array<Bytes, 2> edited, candidates;
      std::array<bool, 2> check_border{};
      for (std::size_t tile = 0; tile < edited.size(); ++tile)
      {
        std::ifstream stream(argv[4 + 3 * tile]);
        require(bool(stream), "Cannot open the paired terrain snapshot.");
        edited[tile] = Diagnostic::replay(original[tile], lod[tile], stream, true);
        check_border[tile] = !TerrainLodUpdater::changedApronNeighbors(original[tile], edited[tile]).empty();
      }
      auto const rebuild = [&](std::size_t tile, TerrainLodAnchors const& forced) {
        TerrainLodAnchors retained;
        candidates[tile] = TerrainLodUpdater::update(original[tile], lod[tile], edited[tile], nullptr, false, true,
          check_border[tile], nullptr, &forced, &retained);
        return retained;
      };
      std::vector<TerrainLodAnchors> const retained{rebuild(0, {}), rebuild(1, {})};
      auto const neighbor = [&](std::size_t tile, int x, int z) -> std::optional<std::size_t> {
        int const sign = tile ? -1 : 1;
        return x == dx * sign && z == dz * sign ? std::optional<std::size_t>{1 - tile} : std::nullopt;
      };
      Noggit::Formats::ADT::coordinateTerrainLodAnchors(retained, neighbor, rebuild);
      std::cout << "Rebuilt LOD fingerprints " << Diagnostic::checksum(candidates[0])
                << ' ' << Diagnostic::checksum(candidates[1]) << '\n';
      TerrainLodUpdater::verifySharedBorder({original[0], lod[0], edited[0], candidates[0]},
                                           {original[1], lod[1], edited[1], candidates[1]}, dx, dz);
      std::cout << "PASS: the captured edit satisfies Forever terrain border validation.\n";
      return 0;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--replay-snapshot")
    {
      require(argc == 5, "Usage: terrain_lod_updater --replay-snapshot ROOT LOD SNAPSHOT");
      auto const original = read(argv[2]), native_lod = read(argv[3]);
      std::ifstream snapshot(argv[4]);
      require(bool(snapshot), "Cannot open Forever terrain snapshot.");
      auto const edited = Noggit::Formats::ADT::ForeverTerrainDiagnostic::replay(original, native_lod, snapshot);
      std::string diagnostics;
      (void)TerrainLodUpdater::update(original, native_lod, edited, &diagnostics, false, true);
      std::cout << "PASS: the captured height edit satisfies Forever terrain LOD validation. " << diagnostics << '\n';
      return 0;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--windows-stroke-fixture")
    {
      require(argc == 5, "Usage: terrain_lod_updater --windows-stroke-fixture ROOT LOD SNAPSHOT");
      std::ifstream capture(argv[4]);
      require(bool(capture), "Cannot open the captured Windows stroke fixture.");
      windowsStrokeFixture(read(argv[2]), read(argv[3]), capture);
      std::cout << "PASS: exact 276-edit Windows stroke replay, save, reopen, undo, and redo.\n";
      return 0;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--windows-skirt-stroke-fixture")
    {
      require(argc == 5, "Usage: terrain_lod_updater --windows-skirt-stroke-fixture ROOT LOD SNAPSHOT");
      std::ifstream capture(argv[4]);
      require(bool(capture), "Cannot open the exact Windows skirt stroke snapshot.");
      windowsSkirtStrokeFixture(read(argv[2]), read(argv[3]), capture);
      std::cout << "PASS: exact 198-edit Windows skirt stroke replay, locally validated save, reopen, undo, and redo.\n";
      return 0;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--paired-seam-fixture")
    {
      require(argc == 4, "Usage: terrain_lod_updater --paired-seam-fixture TILE_DIRECTORY PENDING_CAPTURE");
      std::ifstream capture(argv[3]);
      require(bool(capture), "Cannot open the pending Windows seam capture.");
      nativePairedSeamFixture(argv[2], capture);
      std::cout << "PASS: independent Azeroth 31,26 / 32,26 shared-border edits; Windows capture still requires its original inputs.\n";
      return 0;
    }
    if ((argc == 3 || argc == 4) && std::string_view{argv[1]} == "--forever-wet")
    {
      auto const& fixture = Noggit::Tests::wetTileFixture(argc == 4 ? argv[3] : "31_27");
      native_wet_fixture(argv[2], fixture);
      std::cout << "PASS: stock Forever 71037 Azeroth " << fixture.displayName() << " wet-tile terrain preservation.\n";
      return 0;
    }
    curtain_resegmentation_tests();
    replay_snapshot_tests();
    reference_tests();
    for (int layout = 0; layout < 4; ++layout)
    {
      std::string diagnostics;
      auto result = TerrainLodUpdater::update(root(false), lod(false, layout), root(false, 10), &diagnostics);
      require(result == lod(false, layout, 10), "Orientation, skirts, bounds or preserved chunks differ.");
      check_bounds(result);
      require(diagnostics.find("XOuter/MaxCorner") != std::string::npos, "Missing layout diagnostics.");
    }
    require(TerrainLodUpdater::update(root(true), lod(true), root(true, 2)) == lod(true, 0, 2),
            "Equivalent ambiguous output must be allowed.");
    rejects([&] { (void)TerrainLodUpdater::update(root(true), lod(true), root(false)); });
    auto truncated = root(false); truncated.pop_back();
    rejects([&] { (void)TerrainLodUpdater::update(truncated, lod(false), root(false)); });
    auto bad_lod = lod(false); put(bad_lod, 4, 0xffffffff);
    rejects([&] { (void)TerrainLodUpdater::update(root(false), bad_lod, root(false)); });
    auto oversized_parts = bodies(lod(false));
    oversized_parts["MLVH"].resize(65537 * 4);
    oversized_parts["MLSI"].resize((65537 - 33025) * 2);
    Bytes oversized_lod;
    for (auto const& [name, bytes] : oversized_parts) append(oversized_lod, name.c_str(), bytes);
    rejects([&] { (void)TerrainLodUpdater::inspectReference(root(false), oversized_lod); });
    rejects([&] { (void)TerrainLodUpdater::update(root(false), oversized_lod, root(false)); });
    bad_lod = lod(false);
    // MLSI is immediately before the final TEST chunk; invalid grid index.
    bad_lod[bad_lod.size() - 15] = 255; bad_lod[bad_lod.size() - 14] = 255;
    rejects([&] { (void)TerrainLodUpdater::update(root(false), bad_lod, root(false)); });
    rejects([&] { (void)TerrainLodUpdater::update(root(false, 1000000), lod(false), root(false)); });
    auto nan_root = root(false); put(nan_root, 12 + 72 + 8 + 128 + 8, 0x7fc00000);
    rejects([&] { (void)TerrainLodUpdater::update(nan_root, lod(false), root(false)); });
    auto bad_root = root(false); put(bad_root, 8, 17);
    rejects([&] { (void)TerrainLodUpdater::update(bad_root, lod(false), root(false)); });
    bad_root = root(false); put(bad_root, 12 + 72 + 8 + 4, 1);
    rejects([&] { (void)TerrainLodUpdater::update(bad_root, lod(false), root(false)); });
    bad_root = root(false); put(bad_root, 12 + 72 + 8 + 128 + 4, 144 * 4);
    rejects([&] { (void)TerrainLodUpdater::update(bad_root, lod(false), root(false)); });
    bad_lod = lod(false); append(bad_lod, "MLHD", Bytes(28));
    rejects([&] { (void)TerrainLodUpdater::update(root(false), bad_lod, root(false)); });
    constexpr std::size_t first_header = 12 + 72 + 8;
    auto holes = root(false); put(holes, first_header + 60, 1);
    // This fixture has no mesh index chunks, so it cannot cut or close holes.
    bool missing_mesh=false;
    try { (void)TerrainLodUpdater::update(root(false), lod(false), holes); }
    catch(std::runtime_error const& e) { missing_mesh=std::string(e.what()).find("without MLND/MLVI/MLLL")!=std::string::npos; }
    require(missing_mesh,"Changed holes without mesh indices were accepted");
    auto high_holes = root(false);
    put(high_holes, first_header, 0x10000); put(high_holes, first_header + 20, 0x303);
    require(TerrainLodUpdater::update(holes, lod(false), high_holes) == lod(false),
            "Equivalent low/high-resolution holes must be accepted.");
    put(high_holes, first_header + 20, 1);
    rejects([&] { (void)TerrainLodUpdater::update(holes, lod(false), high_holes); });
    auto water = root(false); append(water, "MH2O", {1,2,3,4});
    rejects([&] { (void)TerrainLodUpdater::update(root(false), lod(false), water); });
    rejects([&] { (void)TerrainLodUpdater::update(water, lod(false), water); });
    auto altered_water = water; altered_water.back() = 5;
    rejects([&] { (void)TerrainLodUpdater::update(water, lod(false), altered_water); });
    auto mclq_root = root(false);
    Bytes mclq; append(mclq, "MCLQ", {1,2,3,4});
    constexpr std::size_t first_end = first_header + 128 + 8 + 145 * 4;
    mclq_root.insert(mclq_root.begin() + first_end, mclq.begin(), mclq.end());
    put(mclq_root, first_header - 4, 128 + 8 + 145 * 4 + static_cast<std::uint32_t>(mclq.size()));
    rejects([&] { (void)TerrainLodUpdater::update(root(false), lod(false), mclq_root); });
    require(TerrainLodUpdater::update(mclq_root, lod(false), mclq_root) == lod(false),
            "Unchanged MCLQ must be accepted.");
    auto liquid_type = root(false); put(liquid_type, first_header, 4);
    require(TerrainLodUpdater::update(root(false), lod(false), liquid_type) == lod(false),
            "Legacy liquid flags must not block a Retail MH2O update.");
    hole_tests();
    hole_cut_tests();
    calibration_tests();
    refinement_tests();
    native_preservation_tests();
    native_liquid_apron_tests();
    synthetic_wet_terrain_test();
    std::cout << "PASS: reference inspection, flat noise, four layouts, skirts, preserved bytes, ambiguity, confidence, malformed input, "
                 "closed and partial holes, node borders, long edges, active holes, native local refinement and idempotence.\n";
    // Optional read-only comparison: original dir, edited dir, reference LOD dir.
    if (argc == 4)
    {
      std::size_t compared = 0, unsupported = 0, height_only_compared = 0;
      for (auto const& entry : std::filesystem::directory_iterator(argv[3]))
      {
        auto name = entry.path().filename().string();
        if (!name.ends_with("_lod.adt")) continue;
        auto root_name = name.substr(0, name.size() - 8) + ".adt";
        auto original = read(std::filesystem::path(argv[1]) / root_name);
        auto source_lod = read(std::filesystem::path(argv[1]) / name);
        auto edited = read(std::filesystem::path(argv[2]) / root_name);
        require(TerrainLodUpdater::update(original, source_lod, height_only(original, edited))
                == read(entry.path()), "Height-only update differs from the reference fixture.");
        ++height_only_compared;
        try
        {
          auto generated = TerrainLodUpdater::update(read(std::filesystem::path(argv[1]) / root_name),
            read(std::filesystem::path(argv[1]) / name), read(std::filesystem::path(argv[2]) / root_name));
          require(generated == read(entry.path()), "LOD output differs from the reference fixture.");
          ++compared;
        }
        catch (std::runtime_error const& e)
        {
          if (std::string(e.what()).find("rebuild is unsupported:") == std::string::npos) throw;
          ++unsupported;
          std::cout << "REQUIRES REBUILD: " << name << ": " << e.what() << '\n';
        }
      }
      require(compared + unsupported > 0, "No oracle files found.");
      std::cout << "PASS: " << compared << " real LOD files match reference fixtures byte-for-byte; "
                << unsupported << " correctly rejected for unsupported topology/water changes.\n";
      std::cout << "PASS: all " << height_only_compared
                << " real height-only edits match reference fixtures byte-for-byte with topology/liquid safeguards enabled.\n";
    }
    return 0;
  }
  catch (std::exception const& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
