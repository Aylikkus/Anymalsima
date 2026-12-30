# Gate F landforms

Started clean at cdbee13a9aa9542753672c08cba2de8b402223e2 after Gate E.
Assets tree 9ff714415b7a5819ab92a710e4de9dd09167e23d. Generator 92 on
both shapes, projection 0 on Torus and 1 on Sphere. Ninja Release, Clang
22.1.8, CMake 4.4.0, C++20 with -O3 -DNDEBUG, DEV_BUILD and BUILD_TESTING
enabled. Gates A through E added the frozen exporter, catalog, saved feature
sets, regional passes and material bindings. Keep those fixtures fixed.

Migrate in table order. Run the frozen baseline after each row and the
offline comparison with controls after the final row.
