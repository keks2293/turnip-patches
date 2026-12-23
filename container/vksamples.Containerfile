FROM localhost/mesa-build-fedora44-wsi-glslang
# Vulkan-Samples on Linux wants X11 + Wayland client headers for GLFW, plus
# the usual build stack. Everything else (glm, stb, imgui, vma, spdlog,
# volk, spirv-cross, glfw, tinygltf, hwcpipe) comes from its submodules.
RUN dnf -y install \
        cmake ninja gcc-c++ python3 \
        libX11-devel libXcursor-devel libXrandr-devel libXi-devel \
        libXfixes-devel libXinerama-devel \
        wayland-devel libxkbcommon-devel \
    && dnf clean all