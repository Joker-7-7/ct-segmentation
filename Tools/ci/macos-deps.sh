#!/bin/bash
set -euo pipefail

sdk=${1:?Specify the SDK directory}
work="$sdk/src"
mkdir -p "$work"

extract() {
    local url=$1 checksum=$2 destination=$3
    local archive="$work/${url##*/}"
    curl -fsSL --retry 3 --retry-all-errors "$url" -o "$archive"
    echo "$checksum  $archive" | shasum -a 256 -c -
    mkdir -p "$destination"
    tar -xf "$archive" -C "$destination" --strip-components=1
}

extract https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-osx-arm64-1.20.1.tgz \
    b678fc3c2354c771fea4fba420edeccfba205140088334df801e7fc40e83a57a "$sdk/ort"
extract https://github.com/MIC-DKFZ/ToothSeg/archive/b29d1017fa124f89645fa56f98649e3f3f43bdb0.tar.gz \
    0ae3fdf38f96ca4cb699ca6ddcd20ee12818dc4becbc4f68f8345f99d04b7184 "$sdk/ToothSeg"

# Homebrew's VTK contains GUISupportQt but ships without the remote DICOM module.
extract https://github.com/dgobbi/vtk-dicom/archive/d29a996ab2a49375a59cef5e381c1c25185ffa50.tar.gz \
    11526c861cc7778462ec1107b0457d3255f7ff00a0c46d98bd54000901659a2d "$work/vtk-dicom"
cmake -S "$work/vtk-dicom" -B "$work/build" -G Ninja \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.10 -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$sdk" -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_PROGRAMS=OFF -DBUILD_PYTHON_WRAPPERS=OFF
cmake --build "$work/build" --target install
