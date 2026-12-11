#include <noggit/formats/adt/ObjectCoverage.hpp>
#include <noggit/MapHeaders.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <iostream>
#include <stdexcept>

namespace Coverage = Noggit::Formats::ADT::ObjectCoverage;

void check(bool condition, char const* message)
{
  if (!condition)
    throw std::runtime_error(message);
}

void checkBoundaryCoverage(Coverage::Bounds const& bounds)
{
  auto const xTiles = Coverage::gridRange(bounds[0].x, bounds[1].x, TILESIZE, 64);
  check(xTiles == std::array<std::size_t, 2>{30, 31}, "Missing neighboring tile");
  auto const xChunks = Coverage::gridRange(bounds[0].x, bounds[1].x, CHUNKSIZE, 64 * 16);
  check(xChunks == std::array<std::size_t, 2>{30 * 16 + 15, 31 * 16}, "Missing boundary chunks");
}

int main()
{
  try
  {
    // Collision_Rectangle.m2 (FDID 1488891), native Azeroth 31,28 placement
    // UID 65746653. Its deliberately inverted render box is not geometry.
    std::array<float, 27> const collisionVertices{
      2.563438892f, -0.790733516f, 0.f, -2.538886547f, -0.790733516f, 0.f,
      -2.538886547f, 0.790733516f, 0.f, 2.563438892f, 0.790733516f, 0.f,
      2.563438892f, 0.790733516f, 3.285820007f, 2.563438892f, -0.790733516f, 3.285820007f,
      -2.538886547f, 0.790733516f, 3.285820007f, -2.538886547f, -0.790733516f, 3.285820007f,
      0.012276013f, 0.f, 8.070817947f};
    std::array<std::uint16_t, 42> const collisionIndices{
      0, 1, 2, 2, 3, 0, 0, 3, 4, 4, 5, 0, 3, 2, 6, 6, 4, 3, 2, 1, 7, 7, 6, 2,
      1, 0, 5, 5, 7, 1, 5, 4, 8, 4, 6, 8, 6, 7, 8, 7, 5, 8};
    std::array<std::byte, sizeof(collisionIndices) + sizeof(collisionVertices)> mesh;
    std::memcpy(mesh.data(), collisionIndices.data(), sizeof(collisionIndices));
    std::memcpy(mesh.data() + sizeof(collisionIndices), collisionVertices.data(), sizeof(collisionVertices));
    Coverage::Bounds const invalidRender{glm::vec3(10000000.f), glm::vec3(-10000000.f)};
    check(!Coverage::valid(invalidRender), "Inverted render bounds were accepted");
    auto const collision = Coverage::m2CollisionBounds(mesh, 0, collisionIndices.size(),
                                                      sizeof(collisionIndices), 9);
    check(collision && (*collision)[0] == glm::vec3(-2.538886547f, -0.790733516f, 0.f)
      && (*collision)[1] == glm::vec3(2.563438892f, 0.790733516f, 8.070817947f),
      "Collision-only M2 bounds differ from the native fixture");

    auto m2Transform = glm::translate(glm::mat4(1.f), glm::vec3(16898.169922f, 69.964592f, 15262.648438f))
      * glm::eulerAngleYZX(glm::radians(-90.f), 0.f, 0.f);
    m2Transform = glm::scale(m2Transform, glm::vec3(2406.f / 1024.f));
    auto const original = Coverage::transform(*collision, m2Transform, true);
    check(original[0].y == 69.964592f && original[1].y > 88.f,
      "Native transform lost the collision-only M2's vertical bounds");
    m2Transform[3][0] = 31 * TILESIZE - 1.f;
    auto const moved = Coverage::transform(*collision, m2Transform, true);
    checkBoundaryCoverage(moved);

    // LorderonZeppelinTower.wmo root 114418, group 114419. The native MOVT
    // group vertices include 388 collision-flagged MOPY faces.
    Coverage::Bounds const groupVertices{
      glm::vec3(-16.822044f, -0.004831f, -26.478617f), glm::vec3(16.822046f, 100.457497f, 31.255928f)};
    glm::mat4 const wmoTransform = glm::translate(glm::mat4(1.f), glm::vec3(31 * TILESIZE - 8.f, 0.f, 0.f));
    auto wmoCoverage = Coverage::transform({glm::vec3(-1.f), glm::vec3(1.f)}, wmoTransform, false);
    Coverage::include(wmoCoverage, Coverage::transform(groupVertices, wmoTransform, false));
    checkBoundaryCoverage(wmoCoverage);
    check(wmoCoverage[1].y > 100.f, "WMO group geometry was excluded");

    check(!Coverage::m2CollisionBounds(mesh, 1, 42, sizeof(collisionIndices), 9),
      "Misread index data escaped validation");
    check(!Coverage::m2CollisionBounds(std::span(mesh).first(32), 0, 42, sizeof(collisionIndices), 9),
      "Truncated collision data escaped validation");
    check(!Coverage::m2CollisionBounds(mesh, 0, 42, sizeof(collisionIndices), 8),
      "Out-of-range collision indices escaped validation");
    check(Coverage::gridRange(-3.f, 2.f, TILESIZE, 64) == std::array<std::size_t, 2>{0, 0},
      "Map-edge placement was not clipped safely");
    check(!Coverage::gridRange(-10.f, -2.f, TILESIZE, 64), "Off-map placement appeared in tile zero");
    check(Coverage::gridRange(TILESIZE, TILESIZE, TILESIZE, 64) == std::array<std::size_t, 2>{0, 1},
      "A shared boundary should touch both tiles");
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
