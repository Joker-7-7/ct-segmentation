#!/bin/bash
set -euo pipefail

sdk=${1:?Specify the SDK directory}
app="$PWD/out/ci/Segmentation.app"
bin="$app/Contents/MacOS"
resources="$app/Contents/Resources"
licenses="$resources/licenses"
mkdir -p "$licenses" out/dist

cp LICENSE "$licenses/Segmentation.txt"
cp "$sdk/src/vtk-dicom/Copyright.txt" "$licenses/vtk-dicom.txt"
cp "$sdk/ort/LICENSE" "$licenses/ONNX-Runtime.txt"
cp "$sdk/ort/ThirdPartyNotices.txt" "$licenses/ONNX-Runtime-notices.txt"
for package in qtbase qtdeclarative qtsvg vtk itk boost; do
    prefix=$(brew --prefix "$package")
    mkdir -p "$licenses/$package"
    for file in "$prefix"/{LICENSE*,COPYING*,Copyright*,NOTICE*}; do
        if [[ -e "$file" ]]; then
            cp -R "$file" "$licenses/$package/"
        fi
    done
done

# Both executables need a working Frameworks search path after relocation.
macdeployqt "$app" -qmldir="$PWD/Gui/Ui" -executable="$bin/DentalInference" \
    -libpath="$sdk/ort/lib" -no-codesign
python3 Tools/ci/relocate_macos.py "$app" "$sdk/ort/lib"

for file in "$bin/"{Segmentation,DentalInference} \
            "$app/Contents/PlugIns/platforms/libqcocoa.dylib" \
            "$app/Contents/PlugIns/imageformats/libqsvg.dylib" \
            "$resources/toothseg-source/toothseg/datasets/toothfairy2/fdi_pair_distrs.json" \
            "$resources/toothseg-source/scripts/"{toothseg_bootstrap,toothseg_worker,toothseg_inference,pulp_inference}.py; do
    if [[ ! -s "$file" ]]; then
        echo "Missing runtime file: $file" >&2
        exit 1
    fi
done

# Reject links back to a build machine, even for plugins that load on demand.
find "$app/Contents" -type f \( -name '*.dylib' -o -path '*/MacOS/*' -o -path '*.framework/*' -perm -111 \) -print0 \
    | xargs -0 otool -L > out/dependencies.txt
if grep -E '^[[:space:]]+/(opt/|usr/local/|Users/|private/)' out/dependencies.txt; then
    echo "Bundle still depends on external libraries" >&2
    exit 1
fi
codesign --verify --deep --strict --verbose=2 "$app"
ditto -c -k --keepParent "$app" out/dist/ct-segmentation-macos-arm64.zip
shasum -a 256 out/dist/ct-segmentation-macos-arm64.zip
