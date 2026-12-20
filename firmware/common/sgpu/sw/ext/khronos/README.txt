Khronos API headers (third-party code, not changed)

Source: the Ubuntu 24.04 packages libgles-dev and libegl-dev (libglvnd
1.7.0), copied on 2026-11-29 from /usr/include. The generated headers come
from the Khronos registries:
  https://github.com/KhronosGroup/OpenGL-Registry
  https://github.com/KhronosGroup/EGL-Registry

File                 License (SPDX line in the file)   Text
GLES/gl.h            MIT                                LICENSE-MIT.txt
GLES/glext.h         MIT                                LICENSE-MIT.txt
GLES/glplatform.h    Apache-2.0                         LICENSE-Apache-2.0.txt
EGL/egl.h            Apache-2.0                         LICENSE-Apache-2.0.txt
EGL/eglplatform.h    Apache-2.0                         LICENSE-Apache-2.0.txt
KHR/khrplatform.h    MIT-style (text in the file)       LICENSE-MIT.txt

sgpuGL (sw/sgpugl) uses these headers with -I sw/ext/khronos. It implements
a subset of the declared functions (doc/GL_PROFILE.md).
