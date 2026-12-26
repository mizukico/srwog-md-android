# iOS app icons

`AppIcon-<size>.png` is the iOS app-icon set for the flat game bundle. It is derived from the
game's official ICON0 (CUSA04712 01.01), a 512x512 RGB PNG with no alpha channel:

- source: `icon/ICON0.png` (workspace, not committed to this repo)
- source size: 424,429 bytes, RIFF/PNG RGB, sha256
  `c487671552d92cfb027d10aa835950a6974a43102efb6bded1ecd4ab4d766239`

Pipeline: Pillow `Image.resize((1024, 1024), LANCZOS)`, then `UnsharpMask(radius=1.4,
percent=40, threshold=2)` to recover some edge crispness lost in the 2x enlargement. Every
smaller size is a `LANCZOS` downsample of that 1024 master. All files are 8-bit RGB PNG
(no alpha) with `optimize=True`.

Shipped pixel sizes: 20, 29, 40, 58, 60, 76, 80, 87, 120, 152, 167, 180, 1024.

`pkg/cli/ios_icons.go` embeds `iosicons/*.png`; `packageIOSApp` copies them to the `.app`
root and `iosInfoPlist` lists these exact names under
`CFBundleIcons -> CFBundlePrimaryIcon -> CFBundleIconFiles` (plus `CFBundleIcons~ipad` and
the legacy top-level `CFBundleIconFiles`). There is no `CFBundleIconName` and no
`Assets.car`: this build has no `actool` step.

Generator (workspace, not committed): `_i1_work/make_ios_icons.py`.
