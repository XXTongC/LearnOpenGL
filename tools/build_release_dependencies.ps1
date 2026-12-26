# Match the bundled Assimp 5.4.3 headers. Build outside the checkout.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$WorkDirectory)

$ErrorActionPreference = 'Stop'
$lib = Join-Path (Split-Path $PSScriptRoot) 'third_party/lib'
$names = 'assimp-vc143-mt.lib', 'zlibstatic.lib', 'glfw3-release.lib'
foreach ($name in $names) {
    if (Test-Path -LiteralPath (Join-Path $lib $name)) {
        throw "Release dependency already exists: $name. This script only installs a fresh set."
    }
}
$root = (New-Item -ItemType Directory -Path $WorkDirectory).FullName
$source = Join-Path $root 'assimp'
$build = Join-Path $root 'dep'
git clone --depth=1 --branch v5.4.3 --single-branch --filter=blob:none --sparse https://github.com/assimp/assimp.git $source
if ($LASTEXITCODE -or (git -C $source rev-parse HEAD) -ne 'c35200e38ea8f058812b83de2ef32c6093b0ece2') {
    throw 'Unexpected Assimp revision'
}
git -C $source sparse-checkout set code cmake-modules contrib include packaging
if ($LASTEXITCODE) { throw 'Assimp checkout failed' }
cmake -G 'Visual Studio 17 2022' -A x64 -S $source -B $build -DBUILD_SHARED_LIBS=OFF -DASSIMP_BUILD_ZLIB=ON -DASSIMP_BUILD_TESTS=OFF -DASSIMP_INSTALL=OFF -DASSIMP_WARNINGS_AS_ERRORS=OFF
if ($LASTEXITCODE) { throw 'Assimp configuration failed' }
cmake --build $build --config Release --target assimp -j 4
if ($LASTEXITCODE) { throw 'Release dependency build failed' }
$glfw = Join-Path $root 'glfw'
$glfwBuild = Join-Path $root 'glfw-build'
git clone --depth=1 --branch 3.4 https://github.com/glfw/glfw.git $glfw
if ($LASTEXITCODE -or (git -C $glfw rev-parse HEAD) -ne '7b6aead9fb88b3623e3b3725ebb42670cbe4c579') {
    throw 'Unexpected GLFW revision'
}
cmake -G 'Visual Studio 17 2022' -A x64 -S $glfw -B $glfwBuild -DGLFW_BUILD_TESTS=OFF -DGLFW_BUILD_EXAMPLES=OFF -DGLFW_BUILD_DOCS=OFF -DBUILD_SHARED_LIBS=OFF
if ($LASTEXITCODE) { throw 'GLFW configuration failed' }
cmake --build $glfwBuild --config Release --target glfw -j 4
if ($LASTEXITCODE) { throw 'GLFW build failed' }
$files = Get-Item "$build/lib/Release/$($names[0])", "$build/contrib/zlib/Release/$($names[1])", "$glfwBuild/src/Release/glfw3.lib"
foreach ($i in 2, 1, 0) {
    $dest = Join-Path $lib $names[$i]
    [IO.File]::Copy($files[$i].FullName, $dest, $false)
    Get-FileHash $dest
}
