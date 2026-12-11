{
  description = "inkypaint: the runtime and the Qt 6 Quick launcher for Linux (SPDX-License-Identifier: GPL-3.0-or-later)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs systems;

      repoSrc = pkgs: pkgs.lib.cleanSourceWith {
        src = ./.;
        filter = path: type:
          let name = baseNameOf path;
          in !(builtins.elem name [
            ".git" ".cache" "build" "local" "work" "recompiled" "logs" "flake.nix" "flake.lock"
          ]) && !(type == "symlink");
      };
    in
    {
      packages = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          lib = pkgs.lib;
          qt = pkgs.qt6;
          llvm = pkgs.llvmPackages.llvm;
          # SDL loads these at run time with dlopen, so no DT_NEEDED names
          # them: the RPATH must keep their folders.
          runtimeLibs = with pkgs; [
            libX11 libXext libXcursor libXfixes libXi libXrandr
            libXScrnSaver libXtst libXrender libxcb
            xcbutil xcbutilimage xcbutilkeysyms xcbutilwm xorgproto
            libxkbcommon wayland libdecor alsa-lib vulkan-loader libGL
          ];
          runtimeRpath = pkgs.lib.makeLibraryPath runtimeLibs;
          # The launcher's version, from the line that sets it. The file also has "unset(INKYPAINT_VERSION CACHE)",
          # whose text holds "set(INKYPAINT_VERSION" too, so the match is on the whole line.
          launcherLines = lib.splitString "\n" (builtins.readFile ./src/launcher-qt/CMakeLists.txt);
          versionMatch = lib.findFirst (m: m != null) null
            (map (line: builtins.match "set\\(INKYPAINT_VERSION \"([0-9.]+)\"\\).*" line) launcherLines);
          version = if versionMatch == null then
            lib.warn "flake: src/launcher-qt/CMakeLists.txt has no set(INKYPAINT_VERSION \"x.y.z\") line" "0.0.0"
          else builtins.head versionMatch;

          # The runtime's dependencies, pinned in cmake/dependencies.cmake. The
          # build is not allowed on the network, so every download becomes a
          # file:// URL of a store path.
          fetch = url: sha256: pkgs.fetchurl { inherit url sha256; };
          deps = {
            cpm = fetch "https://github.com/cpm-cmake/CPM.cmake/releases/download/v0.43.2/CPM.cmake"
              "49a3bef91ceb65bb66d57255e12d1ffd22abc2f6408fa9fe4534c544a2f232aa";
            lz4 = fetch "https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz"
              "537512904744b35e232912055ccf8ec66d768639ff3abe5788d90d792ec5f48b";
            yyjson = fetch "https://github.com/ibireme/yyjson/archive/refs/tags/0.13.0.tar.gz"
              "34e0f62a2bc11ab20d601e8ca1cc2b2079503aa45119a19133d89d19b94a0fae";
            cgltf = fetch "https://github.com/jkuhlmann/cgltf/archive/refs/tags/v1.15.tar.gz"
              "84e352092e5cd6aab7f66de62ddb66beb5e6f18d412ca9d12950d7a55bfef25a";
            xxhash = fetch "https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.4.tar.gz"
              "5738270935e7c3d38a79b3adf7c9692566ce7895a25f67de43ad52ab504acd32";
            tracy = fetch "https://github.com/wolfpld/tracy/archive/refs/tags/v0.14.1.tar.gz"
              "sha256-v0r1Z+nHUk0H88qnRfrQL7M71WlPEZEHUDgtHvuyUcE=";
            enet = fetch "https://github.com/lsalzman/enet/archive/refs/tags/v1.3.18.tar.gz"
              "28603c895f9ed24a846478180ee72c7376b39b4bb1287b73877e5eae7d96b0dd";
            zstd = fetch "https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz"
              "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3";
            openssl = fetch "https://github.com/openssl/openssl/releases/download/openssl-4.0.3/openssl-4.0.3.tar.gz"
              "325b5c806167c13b40b1ffeadfe0248197c00eccc4cf123ec1e28d2d2fd216d9";
            curl = fetch "https://curl.se/download/curl-8.23.0.tar.xz"
              "8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5";
            cacert = fetch "https://curl.se/ca/cacert-2026-10-20.pem"
              "796f1389bfea13c0ed78f663b765baaff54a508e5483786bd6ece73c5e3e3cbe";
            vulkan-headers = fetch "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.367.tar.gz"
              "0df7d58b5df617e0a6a17dec521af459206719f9c7cb12d05d09275597c16f70";
            volk = fetch "https://github.com/zeux/volk/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz"
              "1547d8d74395d4048fb3f4a6313da56db626e89b55db238d0d7e8944c8a645f3";
            ffmpeg = fetch "https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz"
              "8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e";
            dav1d = fetch "https://downloads.videolan.org/pub/videolan/dav1d/1.5.4/dav1d-1.5.4.tar.xz"
              "686616b7c69eb88d44459391ab25cac13b6647a3b288835c5784e71c1514a5c5";
            vma = fetch "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.5.0.tar.gz"
              "c5f3db848fca9cb9726b41f256cc3007773321fa92a86d1e0902e66474e8a9e3";
            renderdoc = fetch "https://raw.githubusercontent.com/baldurk/renderdoc/v1.46/renderdoc/api/app/renderdoc_app.h"
              "b7005e7dc34c3635046868bbd76d81b9b055aede0f56daa0bd39fedee0639ffb";
            sdl3 = fetch "https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.18.tar.gz"
              "c4b08b950bd29d83caae0ab8d884298d27046a9d30700fb42841c50992665c90";
            libdeflate = fetch "https://github.com/ebiggers/libdeflate/archive/refs/tags/v1.26.tar.gz"
              "bba03fffc5538576213675ce6968fcff6ce2e67d82e4d5febea2d05f9f13cf85";
            plutovg = fetch "https://github.com/sammycage/plutovg/archive/refs/tags/v1.3.3.tar.gz"
              "2b0d17a6e016f47b86f9c00e2cb82600041b1ea1f7d2a00c2d46ae542cbfed3c";
            lunasvg = fetch "https://github.com/sammycage/lunasvg/archive/refs/tags/v3.5.0.tar.gz"
              "1abf1472ee6c4d19797916e8cc3c2e4b628e0d81178ffac60bdb0d457e32c690";
            yuzu-font = fetch "https://raw.githubusercontent.com/eden-emulator/mirror/2b87305d319f0bd04da36fb96314934f37b12637/src/core/file_sys/system_archive/data/font_nintendo_extended.cpp"
              "6fbbf5176ff4fd2024f9d150c889477f6b45ece4ac5e45d51286e32f8b13a6f2";
            noto-jp = fetch "https://raw.githubusercontent.com/scarletnx/ScarletNX/777f377013806bc4cdbbc0306eca6e7e9c835df2/dist/fonts/NotoSansJP-Subset.ttf"
              "0941fc22edbe0b3b9e8306d4a2feae5e9c0fbd25942600564cc3edb69da88e62";
            noto-sc = fetch "https://raw.githubusercontent.com/scarletnx/ScarletNX/777f377013806bc4cdbbc0306eca6e7e9c835df2/dist/fonts/NotoSansSC-Subset.ttf"
              "fa874173ff129ef89f6e24e432ab14a51124a21aae7a1860e9c8146337631312";
            noto-tc = fetch "https://raw.githubusercontent.com/scarletnx/ScarletNX/777f377013806bc4cdbbc0306eca6e7e9c835df2/dist/fonts/NotoSansTC-Subset.ttf"
              "58aac9005ce3f61a1ed1bf052fce327b4a97e99540c45a25da23a8bf162402fa";
            noto-kr = fetch "https://raw.githubusercontent.com/scarletnx/ScarletNX/777f377013806bc4cdbbc0306eca6e7e9c835df2/dist/fonts/NotoSansKR-Subset.ttf"
              "ce9a4a8c87c60350440b8e0c77c0af77738ed86a145c85ce031cddf51dbbb9eb";
          };

          notoFonts = pkgs.runCommand "inkypaint-noto-fonts" { } ''
            mkdir -p "$out"
            cp ${deps.noto-jp} "$out/NotoSansJP-Subset.ttf"
            cp ${deps.noto-sc} "$out/NotoSansSC-Subset.ttf"
            cp ${deps.noto-tc} "$out/NotoSansTC-Subset.ttf"
            cp ${deps.noto-kr} "$out/NotoSansKR-Subset.ttf"
          '';
          cacertDir = pkgs.runCommand "inkypaint-cacert" { } ''
            mkdir -p "$out"
            cp ${deps.cacert} "$out/cacert-2026-10-20.pem"
          '';
          renderdocHeader = pkgs.runCommand "inkypaint-renderdoc-app" { } ''
            mkdir -p "$out"
            cp ${deps.renderdoc} "$out/renderdoc_app.h"
          '';

          # The URLs as cmake/dependencies.cmake writes them, and the store path
          # or directory that replaces each. ${CPM_VERSION} is a CMake variable.
          urlPatches = [
            { from = "https://github.com/cpm-cmake/CPM.cmake/releases/download/v\${CPM_VERSION}/CPM.cmake"; to = "${deps.cpm}"; }
            { from = "https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz"; to = deps.lz4; }
            { from = "https://github.com/ibireme/yyjson/archive/refs/tags/0.13.0.tar.gz"; to = deps.yyjson; }
            { from = "https://github.com/jkuhlmann/cgltf/archive/refs/tags/v1.15.tar.gz"; to = deps.cgltf; }
            { from = "https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.4.tar.gz"; to = deps.xxhash; }
            { from = "https://github.com/wolfpld/tracy/archive/refs/tags/v0.14.1.tar.gz"; to = deps.tracy; }
            { from = "https://github.com/lsalzman/enet/archive/refs/tags/v1.3.18.tar.gz"; to = deps.enet; }
            { from = "https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz"; to = deps.zstd; }
            { from = "https://github.com/openssl/openssl/releases/download/openssl-4.0.3/openssl-4.0.3.tar.gz"; to = deps.openssl; }
            { from = "https://curl.se/download/curl-8.23.0.tar.xz"; to = deps.curl; }
            { from = "https://curl.se/ca/"; to = "${cacertDir}/"; }
            { from = "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.367.tar.gz"; to = deps.vulkan-headers; }
            { from = "https://github.com/zeux/volk/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz"; to = deps.volk; }
            { from = "https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz"; to = deps.ffmpeg; }
            { from = "https://downloads.videolan.org/pub/videolan/dav1d/1.5.4/dav1d-1.5.4.tar.xz"; to = deps.dav1d; }
            { from = "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.5.0.tar.gz"; to = deps.vma; }
            { from = "https://raw.githubusercontent.com/baldurk/renderdoc/v1.46/renderdoc/api/app/renderdoc_app.h"; to = "${renderdocHeader}/renderdoc_app.h"; }
            { from = "https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.18.tar.gz"; to = deps.sdl3; }
            { from = "https://github.com/ebiggers/libdeflate/archive/refs/tags/v1.26.tar.gz"; to = deps.libdeflate; }
            { from = "https://github.com/sammycage/plutovg/archive/refs/tags/v1.3.3.tar.gz"; to = deps.plutovg; }
            { from = "https://github.com/sammycage/lunasvg/archive/refs/tags/v3.5.0.tar.gz"; to = deps.lunasvg; }
            { from = "https://raw.githubusercontent.com/scarletnx/ScarletNX/777f377013806bc4cdbbc0306eca6e7e9c835df2/dist/fonts"; to = notoFonts; }
            { from = "https://raw.githubusercontent.com/eden-emulator/mirror/2b87305d319f0bd04da36fb96314934f37b12637/src/core/file_sys/system_archive/data/font_nintendo_extended.cpp"; to = deps.yuzu-font; }
          ];

          # Build the runtime from this checkout. FetchContent validates each
          # URL_HASH after it copies the file from the store. The Tracy variant
          # is the development build that a profile run uses: it keeps frame
          # pointers and debug info and is not deployed by the launcher.
          mkScarletnx = tracy: pkgs.stdenv.mkDerivation {
            pname = if tracy then "scarletnx-tracy" else "scarletnx";
            version = version;

            src = repoSrc pkgs;
            sourceRoot = "source";

            # ccache keeps compiled objects between builds. Its folder is outside
            # the store, so the shell gives CCACHE_DIR to the build (sandbox off).
            # With the default sandbox the folder is inside the build and starts empty.
            impureEnvVars = [ "CCACHE_DIR" ];
            preConfigure = ''
              if [ -z "''${CCACHE_DIR-}" ]; then
                export CCACHE_DIR="''${NIX_BUILD_TOP}/ccache"
              fi
              mkdir -p "$CCACHE_DIR"
            '';

            nativeBuildInputs = with pkgs; [
              ccache
              clang
              cmake
              ninja
              pkg-config
              perl
              nasm
              meson
              python3
              glslang
            ];

            buildInputs = with pkgs; [
              llvm
              libGL
              vulkan-loader
              alsa-lib
              libX11
              libXext
              libXcursor
              libXfixes
              libXi
              libXrandr
              libXScrnSaver
              libXrender
              libXtst
              libxcb
              xcbutil
              xcbutilimage
              xcbutilkeysyms
              xcbutilwm
              xorgproto
              libxkbcommon
              wayland
              wayland-protocols
              libdecor
            ];

            # The runtime links libLLVM and libstdc++ from its RUNPATH, and a
            # garbage collection must keep them.
            propagatedBuildInputs = [ llvm pkgs.stdenv.cc.cc.lib ] ++ runtimeLibs;

            postPatch = lib.concatMapStringsSep "\n"
              (p: "substituteInPlace cmake/dependencies.cmake --replace ${lib.escapeShellArg p.from} ${lib.escapeShellArg "file://${p.to}"}")
              urlPatches;

            cmakeFlags = [
              (if tracy then "-DCMAKE_BUILD_TYPE=RelWithDebInfo" else "-DCMAKE_BUILD_TYPE=Release")
              "-DCMAKE_C_COMPILER=${pkgs.clang}/bin/clang"
              "-DCMAKE_CXX_COMPILER=${pkgs.clang}/bin/clang++"
              "-DLLVM_DIR=${llvm.dev}/lib/cmake/llvm"
              "-DSNX_GLSLANG=${pkgs.glslang}/bin/glslangValidator"
              "-DBUILD_TESTING=OFF"
              "-DSNX_BUILD_TESTING=OFF"
              "-DSNX_BUILD_GUI=OFF"
              "-DSNX_DEPLOY=OFF"
              "-DSNX_JEMALLOC=OFF"
              # Nix strips -march=native from CMAKE_C_FLAGS below, so the runtime takes an explicit
              # CPU: this host's Ryzen 5800X is Zen 3. Remove this line for a portable build.
              "-DSNX_RUNTIME_X86_CPU=znver3"
              (if tracy then "-DSNX_TRACY=ON" else "-DSNX_TRACY=OFF")
            ] ++ (if tracy then [ "-DCMAKE_C_FLAGS=-fno-omit-frame-pointer" "-DCMAKE_CXX_FLAGS=-fno-omit-frame-pointer" ]
                  else [ "-DCMAKE_C_FLAGS=-march=native" "-DCMAKE_CXX_FLAGS=-march=native" ]);

            buildPhase = ''
              runHook preBuild
              cmake --build . --target scarletnx --parallel "$NIX_BUILD_CORES"
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              install -Dm755 scarletnx "$out/bin/scarletnx"
              runHook postInstall
            '';

            # patchELF shrinks the RUNPATH to the libraries that DT_NEEDED
            # names. SDL's dlopen calls need their folders too.
            postFixup = ''
              "${pkgs.patchelf}/bin/patchelf" --add-rpath "${runtimeRpath}" "$out/bin/scarletnx"
            '';

            meta = {
              description = "ScarletNX runtime (scarletnx) for Linux";
              homepage = "https://git.doughston.dev/LinkSol-Network/Inkypaint";
              license = lib.licenses.gpl3Plus;
              mainProgram = "scarletnx";
              platforms = systems;
            };
          };
          scarletnx = mkScarletnx false;
          scarletnx-tracy = mkScarletnx true;

          mkLauncher = runtime: pkgs.stdenv.mkDerivation {
            pname = "inkypaint-launcher";
            version = version;

            src = repoSrc pkgs;

            # The launcher is a CMake project of its own inside the checkout.
            sourceRoot = "source/src/launcher-qt";

            nativeBuildInputs = [
              pkgs.cmake
              pkgs.ninja
              pkgs.pkg-config
              qt.wrapQtAppsHook
            ];

            buildInputs = [
              qt.qtbase
              qt.qtdeclarative
              qt.qtwayland
              pkgs.libGL
              pkgs.vulkan-loader
            ];

            # The runtime in bin/runtime has these in its RUNPATH.
            propagatedBuildInputs = [ llvm pkgs.stdenv.cc.cc.lib ] ++ runtimeLibs;

            # The launcher's controller support fetches SDL3 itself, the same
            # tarball that the runtime's CPM package pins, with the same
            # SHA-256. The build is not allowed on the network, so the URL
            # becomes the store path again.
            postPatch = ''
              substituteInPlace controller.cmake \
                --replace ${lib.escapeShellArg "https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.18.tar.gz"} \
                          ${lib.escapeShellArg "file://${deps.sdl3}"}
            '';

            cmakeFlags = [
              "-DCMAKE_BUILD_TYPE=Release"
              "-DBUILD_TESTING=OFF"
            ];

            postInstall = ''
              mkdir -p "$out/bin"
              mv "$out/inkypaint" "$out/bin/inkypaint"

              install -Dm644 "$src/dist/launcher/AppIcon-1024.png" \
                "$out/share/icons/hicolor/1024x1024/apps/inkypaint.png"

              mkdir -p "$out/share/applications"
              cat > "$out/share/applications/inkypaint.desktop" <<EOF
              [Desktop Entry]
              Type=Application
              Name=inkypaint
              Comment=Set up, configure and run Splatoon 3
              Exec=inkypaint %U
              Icon=inkypaint
              Terminal=false
              Categories=Game;Utility;
              StartupWMClass=inkypaint
              EOF
            '';

            # The runtime goes in after the Qt hook, which would wrap it as a
            # second launcher. Without a packaged runtime the launcher looks
            # for one that a checkout builds, or takes INKYPAINT_RUNTIME.
            postFixup = ''
              ${lib.optionalString (runtime != null) ''
                install -Dm755 "${runtime}/bin/scarletnx" "$out/bin/runtime/scarletnx"
              ''}
              mv "$out/bin/inkypaint" "$out/bin/.inkypaint-qt"
              cat > "$out/bin/inkypaint" <<'WRAPPER'
              #!${pkgs.runtimeShell}
              self=$(${pkgs.coreutils}/bin/readlink -f "$0")
              launcher=$(${pkgs.coreutils}/bin/dirname "$self")
              if [ -z "''${INKYPAINT_RUNTIME-}" ] && [ ! -x "$launcher/runtime/scarletnx" ]; then
                find_runtime() {
                  d=$1
                  while :; do
                    if [ -f "$d/src/nx/CMakeLists.txt" ] &&
                       [ -f "$d/src/launcher-qt/CMakeLists.txt" ]; then
                      for b in build/linux build/default build; do
                        if [ -x "$d/$b/scarletnx" ]; then
                          printf '%s\n' "$d/$b/scarletnx"
                          return 0
                        fi
                      done
                      return 1
                    fi
                    [ "$d" = "/" ] && return 1
                    d=$(${pkgs.coreutils}/bin/dirname "$d")
                  done
                }
                if [ -x "$PWD/scarletnx" ]; then
                  INKYPAINT_RUNTIME=$PWD/scarletnx
                else
                  INKYPAINT_RUNTIME=$(find_runtime "$PWD")
                fi
                export INKYPAINT_RUNTIME
              fi
              exec "$launcher/.inkypaint-qt" "$@"
              WRAPPER
              chmod 0755 "$out/bin/inkypaint"
            '';

            meta = {
              description = if runtime == null
                then "inkypaint Qt 6 Quick launcher for Linux"
                else "inkypaint Qt 6 Quick launcher for Linux, with the runtime";
              homepage = "https://git.doughston.dev/LinkSol-Network/Inkypaint";
              license = lib.licenses.gpl3Plus;
              mainProgram = "inkypaint";
              platforms = systems;
            };
          };
        in
        {
          inherit scarletnx scarletnx-tracy;
          inkypaint = mkLauncher scarletnx;
          inkypaint-launcher = mkLauncher null;
          default = self.packages.${system}.inkypaint;
        });

      devShells = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          default = pkgs.mkShell {
            packages = [ pkgs.ccache ];
            # Volk and the frame-capture integration use dlopen; local builds have no package RPATH for them.
            LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath [ pkgs.vulkan-loader pkgs.renderdoc ];
            # Loading librenderdoc alone does not register its Vulkan capture layer.
            VK_ADD_IMPLICIT_LAYER_PATH = "${pkgs.renderdoc}/share/vulkan/implicit_layer.d";
            inputsFrom = [
              self.packages.${system}.scarletnx
              self.packages.${system}.inkypaint-launcher
            ];
          };
        });
    };
}
