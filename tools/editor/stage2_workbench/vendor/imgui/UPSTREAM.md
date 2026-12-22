# Dear ImGui Source

The files in this directory are from the official Dear ImGui
`v1.92.6-docking` tag (`2a1b69f05748ad909f03acf4533447cac1331611`).
The fixed source archive is
`https://github.com/ocornut/imgui/archive/refs/tags/v1.92.6-docking.tar.gz`.
The downloaded archive SHA-256 was
`5e84cdaa6a6041586a0d11a3071b749734a0439d66fdbdad37ae5b27e37d396c`.

The core sources and headers, SDL3 and SDL_GPU3 backends, shader header, and
`LICENSE.txt` are copied together from that tag. CMake compiles these local
files; it does not fetch or update the dependency during configuration.
The embedded Editor enables docking within the main SDL window only. It does
not enable ImGui's separate platform viewports.
