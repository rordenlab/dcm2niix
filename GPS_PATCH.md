# GPS-derived DICOM detection patch

This patch adds `isGPS` to `TDICOMdata`, initializes it to `false`, and detects `GPS` in
DICOM tag `(0008,0008) Image Type`. Matches are also marked as derived so the existing
`-i y` ignore-derived-image filter excludes them.

## Apply

From the repository root:

```bash
python3 tools/apply_gps_patch.py
```

The script modifies:

- `console/nii_dicom.h`
- `console/nii_dicom.cpp`

Then review and commit/build:

```bash
git diff --stat
git diff -- console/nii_dicom.h console/nii_dicom.cpp
cmake -S . -B build
cmake --build build -j
```
