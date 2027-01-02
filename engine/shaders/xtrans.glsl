// LibRaw's X-Trans demosaic (Frank Markesteijn's; third_party/libraw-otaru/xtrans_demosaic.cpp) on the graphics card, step by step with the
// same integers and floats, so the same bits (plan 37 task 4; engine/xtrans.cpp). One invocation is one pixel of one tile of a wave.
// The CPU's order inside a tile does not matter: no step reads a pixel that the same step writes.
layout(local_size_x = 16, local_size_y = 16) in;
layout(push_constant) uniform P { int W, H, wave, band0, sgrow, sgcol, base; } p;
layout(set = 0, binding = 0) buffer I { uvec2 image[]; };   // r|g<<16, b|max<<16
layout(set = 0, binding = 1) buffer R { uvec2 rgb[]; };                // r|g<<16, b: tile, plane, row, column
layout(set = 0, binding = 2) buffer L { uvec2 lab[]; };
layout(set = 0, binding = 3) buffer D { float drv[]; };
layout(set = 0, binding = 4) buffer O { uint homo[]; };                // eight counts of four bits
layout(set = 0, binding = 5) readonly buffer T { int hexi[72]; int hext[72]; int cf[36]; float cam[12]; float cb[65536]; };
const int N = 512;
const int NN = N * N;
int tile, top, left, mrow, mcol, row, col, y, x;
void where() {
    tile = int(gl_GlobalInvocationID.z);
    int band = p.band0 + tile;
    top = 3 + band * (N - 16); left = 3 + (p.wave - 2 * band) * (N - 16);
    mrow = min(top + N, p.H - 3); mcol = min(left + N, p.W - 3);
    x = int(gl_GlobalInvocationID.x); y = int(gl_GlobalInvocationID.y); row = top + y; col = left + x;
}
int fcol(int r, int c) { return cf[(r + 6) % 6 * 6 + (c + 6) % 6]; }
int at(int plane) { return (tile * 8 + plane) * NN + y * N + x; }
ivec3 un(uvec2 v) { return ivec3(v.x & 65535u, v.x >> 16, v.y & 65535u); }
uvec2 pk(ivec3 v) { return uvec2(uint(v.r) | uint(v.g) << 16, uint(v.b)); }
int clip16(int v) { return clamp(v, 0, 65535); }
int lim(int v, int lo, int hi) { return max(lo, min(v, hi)); }
