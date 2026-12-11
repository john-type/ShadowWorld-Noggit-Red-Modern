# OpenGL errors observed during Forever live testing

The live test reported repeated `GL_INVALID_OPERATION` messages. The exact triggering call and the affected render passes remain unconfirmed. Keep this issue open as a separate Windows rendering investigation. The map export comparison checks persistent files and has no coverage of driver state.

Noggit's wrapped calls report pending `glGetError()` entries when their context-check object leaves scope. The reported function is a useful starting point, but an error left by an earlier unwrapped call can be reported by the next wrapper. Capture the first occurrence as well as the repeated sequence. [OpenGL context checks](../src/opengl/context.inl#L39-L120)

For a follow-up live session, record the editor commit and configuration, GPU and driver version, OpenGL version and profile, client build, map and tile, and the actions immediately before the first error. Compare a fresh editor session at tile **31,28** with **Render Detail Doodads** off and on. Record whether the first error appears while loading the map, opening ground-effect thumbnails, or performing an edit. Include the relevant portion of `log.txt` and any visible symptoms.

Once there is a reproducible first failure, use an OpenGL debug context or frame capture to identify the failing call and its bound program, buffers or textures. If the issue appears after opening or closing a preview, also record the active Qt context before and after that transition. Keep export acceptance results and the rendering trace independently reproducible.
