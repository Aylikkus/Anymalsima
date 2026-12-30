# Gate D regional selectors

Starting revision 3c548d0dded274be6cff84b06920662f44b00809 was clean.
The assets tree was 1e9a9e86e99c910bb5f28a18c7b96265fbcb5894.
Gates A through C added the reference exporter, compiler, field samplers,
regional extension pass and format 6 snapshots. Native placement still
owned the shipped flags. Both generators use version 92 with projection
0 on Torus and 1 on Sphere. The local Ninja Release build uses Clang
22.1.8, C++20, -O3 -DNDEBUG, DEV_BUILD and BUILD_TESTING enabled.

## Step 1

93c6b7a extended the selector tree and bound tag and feature dependencies.
The existing samplers and independent rolls already used the required
coordinate transforms, explicit salts and precision. All 38 focused
Release checks passed in 4.87 s. T8, S8, T64 and S64 matched the retained
Gate A reference across all eight files per case in 24.89 s during the
build. This four-case check covers 8,320 regions, 144 chunks, 36,864
columns and 589,824 tiles.
