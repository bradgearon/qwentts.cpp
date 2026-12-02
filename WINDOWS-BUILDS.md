# Windows binary releases

This fork leaves the upstream engine source unchanged. The Windows build workflow is manual-only.

1. Open [Actions → Publish Windows binaries](https://github.com/bradgearon/qwentts.cpp/actions/workflows/windows-release.yml). If GitHub has disabled workflows on the fork, enable them.
2. Select **Run workflow** on the default branch (master).
3. The default source_sha is the Six Stars pin, a8a7716b530e49fed537c57711247c12fbbb903c (also used if the input is blank). Enter another full 40-character Git commit SHA-1 to override it. The source commit must be available in the fork (sync upstream first if necessary).
4. Leave publish checked to create a GitHub release automatically, or uncheck it for test artifacts only.

CLI equivalent:

    gh workflow run windows-release.yml --repo bradgearon/qwentts.cpp --ref master -f source_sha=FULL_SHA -f publish=true

The workflow resolves the exact source commit, checks out its recursively pinned GGML submodule, and builds four Windows x64 variants in parallel using MSVC/Visual Studio 2022:

| Asset | Toolchain / requirements |
| --- | --- |
| qwentts-win-cpu-x64.zip | x64 CPU with AVX2/FMA/F16C |
| qwentts-win-cuda12-x64.zip | CUDA 12.9.1, compatible NVIDIA driver |
| qwentts-win-cuda13-x64.zip | CUDA 13.2.0, compatible NVIDIA driver |
| qwentts-win-vulkan-x64.zip | Vulkan SDK 1.4.304.1, compatible Vulkan driver/loader |

The Windows build is not an upstream official binary release. No models are bundled. The ZIPs have a flat layout including the three native executables, applicable GGML and redistributable runtime DLLs, licenses, and BUILD-INFO.json identifying the exact source, submodule, build settings and workflow revision.

When all matrix jobs pass, a separate release job checks the archives, creates SHA256SUMS.txt, and creates a tag of the form:

    win-<full-source-sha>-r<github-run-id>-a<run-attempt>

The tag points at the source commit, not the workflow commit. This avoids moving an existing release tag or replacing a previous binary. If a release was partly created and a retry conflicts, rerun **all jobs** or dispatch a fresh run. The workflow does not push changes to upstream or change the default branch. It does not mark the binary build as the latest upstream release.

Download the desired ZIP from Releases, verify its SHA-256, and extract it. Six Stars requires the CUDA variant and consumes the exact release tag, asset size and checksum in its runtime download manifest. GPU drivers and model weights are installed separately. CI tests compilation, archive layout and CPU startup; CUDA/Vulkan inference must be verified on a GPU-equipped Windows machine before shipping to customers.

See the upstream LICENSE, the bundled dependency notices, and NVIDIA's CUDA redistribution terms (https://docs.nvidia.com/cuda/eula/).

The source-only tag `pinned-a8a7716` is managed by [Tag pinned Six Stars source](https://github.com/bradgearon/qwentts.cpp/actions/workflows/tag-pinned-source.yml). It creates or verifies the tag at the exact source commit without moving an existing tag. This tag is separate from the binary release tags created by the build workflow.
