// Dynamic and fluid particles on the GPU: src/core/particle_solver.cpp in
// compute shaders. That file says what each part does; change the two
// together. gpu_particles.cpp dispatches these passes and fills `data`.
//
// Cooked into sim.sfxpkg, a package of its own: its set 0 is not fx.slang's.

import sfx;

// ------------------------------------------------------------------ memory

struct SimPush
{
    uint capacity;  // slots allocated
    uint slots;     // slots in use, dead ones between them
    uint data;      // the step or look block, into `data`
    uint arg;       // the pass's own
};
[[vk::push_constant]] ConstantBuffer<SimPush> pc;

struct Instance  // ParticleInstance in renderer3d
{
    float4 posSize, color, velRot, extra;
};

// Every field of every particle: field f of slot i is state[f * capacity + i].
[[vk::binding(0, 0)]] RWStructuredBuffer<float4> state;
// The grid's arrays (below), then for every slot its cell, its place in the
// cell order and its id.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> grid;
// What the CPU wrote for this frame: steps, spawns, the look and its curves.
[[vk::binding(2, 0)]] StructuredBuffer<uint4> data;
[[vk::binding(3, 0)]] RWStructuredBuffer<Instance> instances;

static const uint POS = 0;     // xyz: position, w: age
static const uint PREV = 1;    // xyz: position when the substep began, w: life
static const uint VEL = 2;     // xyz: velocity, w: speed before the constraints
static const uint BEFORE = 3;  // xyz: velocity before the constraints, w: lambda
static const uint SHIFT = 4;   // xyz: what a pass worked out, w: with it
static const uint INFO = 5;    // x: size, y: rotation, z: spin (degrees)

static const uint GRID_X = 5, GRID_Y = 6, GRID_Z = 5;
static const uint CELLS = 65536;
static const uint BLOCKS = 256;
static const uint START = 0;                   // CELLS + 1: each cell's first item
static const uint COUNT = START + CELLS + 1;   // CELLS
static const uint BLOCK = COUNT + CELLS;       // BLOCKS: sums over 256 cells
static const uint SLOTS = BLOCK + BLOCKS;
static const uint NOWHERE = 0xffffffffu;

uint at(uint field, uint i) { return field * pc.capacity + i; }
uint cellOf(uint i) { return SLOTS + i; }
uint itemAt(uint k) { return SLOTS + pc.capacity + k; }
uint idOf(uint i) { return SLOTS + 2 * pc.capacity + i; }

bool alive(uint i) { return state[at(POS, i)].w < state[at(PREV, i)].w; }
void kill(uint i) { state[at(POS, i)].w = state[at(PREV, i)].w; }

// ------------------------------------------------------------ the step block

float4 dataF(uint k) { return asfloat(data[pc.data + k]); }
uint4 dataU(uint k) { return data[pc.data + k]; }

float3 gravity() { return dataF(0).xyz; }
float time() { return dataF(0).w; }
float turbulence() { return dataF(1).x; }
float dragFactor() { return dataF(1).y; }
float substep() { return dataF(1).z; }     // seconds
float forceScale() { return dataF(1).w; }
float radius() { return dataF(2).x; }
float reach() { return dataF(2).y; }
float friction() { return dataF(2).z; }
float bounce() { return dataF(2).w; }
float viscous() { return dataF(3).x; }
float cohesion() { return dataF(3).y; }
float share() { return dataF(3).z; }       // of a step in a substep
float pressure() { return dataF(3).w; }
uint forceCount() { return dataU(4).x; }
uint colliderCount() { return dataU(4).y; }
uint spawnCount() { return dataU(4).z; }
bool fluid() { return dataU(4).w != 0; }
uint curves() { return dataU(5).x; }       // into `data`, not the block
float stepTime() { return dataF(5).y; }
static const uint FORCES = 6;              // 3 each
static const uint FORCE_SIZE = 3;
static const uint COLLIDER_SIZE = 5;       // after the forces
static const uint SPAWN_SIZE = 4;          // after the colliders
uint colliderAt(uint c) { return FORCES + forceCount() * FORCE_SIZE + c * COLLIDER_SIZE; }
uint spawnAt(uint s) { return colliderAt(colliderCount()) + s * SPAWN_SIZE; }

// Over-life curves, sampled: colour, then size, erosion and spin.
static const uint CURVE_SAMPLES = 256;
float4 curveAt(uint first, uint row, float t)
{
    float x = saturate(t) * float(CURVE_SAMPLES - 1);
    uint k = min(uint(x), CURVE_SAMPLES - 2);
    float4 a = asfloat(data[first + (k + 0) * 2 + row]);
    float4 b = asfloat(data[first + (k + 1) * 2 + row]);
    return lerp(a, b, x - float(k));
}

// ------------------------------------------------- constants of the solver
// As in particle_solver.h.

static const float POLY6 = 1.5666814;
static const float SPIKY = 14.323945;
static const float REST_DENSITY = POLY6 * 5.15625;
static const float DENSITY_SOFTNESS = 0.25;
static const float MAX_CORRECTION = 0.5;
static const float PUSH_SPEED = 20.0;
static const float NEWBORN = 0.15;
static const float CONTACT_RELAX = 1.5;
static const float SLEEP_SPEED = 0.5;
static const float SPIN_SPEED = 0.5;
static const float FLUID_COHESION = 12.0;
static const float DYNAMIC_COHESION = 0.15;
static const uint CELL_NEIGHBOURS = 32;
static const float IMPACT_SPEED = 0.3;
static const float TAU = 6.28318530718;

// ------------------------------------------------------ forces, colliders

float3 turbulenceField(float3 p, float t)
{
    float3 q = p * 1.7;
    return float3(
        sin(q.y * 1.3 + t * 1.1) + sin(q.z * 2.1 - t * 0.7) * 0.5,
        sin(q.z * 1.1 + t * 0.9) + sin(q.x * 1.9 + t * 1.3) * 0.5,
        sin(q.x * 1.5 - t * 1.2) + sin(q.y * 2.3 + t * 0.8) * 0.5);
}

// Block: position and strength; axis and radius; kind, falloff, absorb radius.
float3 forceAt(uint f, float3 p)
{
    float4 a = dataF(FORCES + f * FORCE_SIZE), b = dataF(FORCES + f * FORCE_SIZE + 1);
    uint4 c = dataU(FORCES + f * FORCE_SIZE + 2);
    uint kind = c.x, falloff = c.y;
    float3 to = a.xyz - p, axis = b.xyz;
    if (kind == 2) to -= axis * dot(to, axis);
    float dist = length(to);
    if (b.w > 0.0 && dist >= b.w) return float3(0.0);
    float s = a.w;
    if (falloff == 1) {
        if (b.w > 0.0) s *= 1.0 - dist / b.w;
    } else if (falloff == 2) {
        s /= 1.0 + dist * dist;
    }
    if (kind == 3) return axis * s;
    if (dist <= 1e-5) return float3(0.0);
    if (kind == 0) return to * (s / dist);
    if (kind == 1) return to * (-s / dist);
    return cross(axis, to) * (-s / dist);
}

struct Hit
{
    float dist;
    float3 normal;
};

// Block: the rows of effect space -> its own; half size and radius; shape,
// bounce, friction and lifetime loss, with the inside flag in the shape's
// eighth bit.
Hit colliderHit(uint c, float3 p)
{
    uint k = colliderAt(c);
    float4 r0 = dataF(k), r1 = dataF(k + 1), r2 = dataF(k + 2), size = dataF(k + 3);
    uint shape = dataU(k + 4).x & 0xff;
    bool inside = (dataU(k + 4).x & 0x100) != 0;
    float3 l = float3(dot(r0, float4(p, 1.0)), dot(r1, float4(p, 1.0)), dot(r2, float4(p, 1.0)));
    float3 n = float3(0.0, 1.0, 0.0);
    float d = l.y;
    if (shape == 1) {
        float len = length(l);
        if (len > 1e-6) n = l / len;
        d = len - size.w;
    } else if (shape == 2) {
        float3 q = abs(l) - size.xyz;
        float3 side = float3(l.x < 0.0 ? -1.0 : 1.0, l.y < 0.0 ? -1.0 : 1.0, l.z < 0.0 ? -1.0 : 1.0);
        float most = max(q.x, max(q.y, q.z));
        if (inside || most <= 0.0) {
            n = q.x > q.y ? (q.x > q.z ? float3(side.x, 0, 0) : float3(0, 0, side.z))
                          : (q.y > q.z ? float3(0, side.y, 0) : float3(0, 0, side.z));
            d = most;
        } else {
            float3 beyond = max(q, float3(0.0));
            d = length(beyond);
            n = beyond / d * side;
        }
    }
    if (inside) {
        d = -d;
        n = -n;
    }
    float3 world = r0.xyz * n.x + r1.xyz * n.y + r2.xyz * n.z;
    float scale = length(world);
    Hit h;
    h.normal = scale < 1e-12 ? float3(0.0, 1.0, 0.0) : world / scale;
    h.dist = scale < 1e-12 ? d : d / scale;
    return h;
}

float3 keptOut(float3 p)
{
    for (uint c = 0; c < colliderCount(); ++c) {
        Hit h = colliderHit(c, p);
        if (h.dist < radius()) p += h.normal * (radius() - h.dist);
    }
    return p;
}

// ------------------------------------------------------------- neighbours

int3 cellCoord(float3 p) { return int3(floor(clamp(p / reach(), float3(-1e9), float3(1e9)))); }

uint cellSlot(int3 c)
{
    return (uint(c.x) & ((1u << GRID_X) - 1))
        | (uint(c.y) & ((1u << GRID_Y) - 1)) << GRID_X
        | (uint(c.z) & ((1u << GRID_Z) - 1)) << (GRID_X + GRID_Y);
}

int3 cellFromSlot(uint s)
{
    return int3(int(s & ((1u << GRID_X) - 1)), int((s >> GRID_X) & ((1u << GRID_Y) - 1)), int(s >> (GRID_X + GRID_Y)));
}

// The particles of one of the 27 cells around a cell. A crowded cell
// shows each particle another part of it, so the work stays bounded.
struct Near
{
    uint first, count, at;

    __init(uint i, int3 home, uint c)
    {
        int3 step = int3(int(c % 3) - 1, int(c / 3 % 3) - 1, int(c / 9) - 1);
        uint slot = cellSlot(home + step);
        first = grid[START + slot];
        count = grid[START + slot + 1] - first;
        at = count > CELL_NEIGHBOURS ? i % count : 0;
    }
    uint seen() { return min(count, CELL_NEIGHBOURS); }
    uint get(uint k) { uint n = at + k; return grid[itemAt(first + (n >= count ? n - count : n))]; }
};

float3 awayFrom(float3 d, float dist, uint i, uint j)
{
    if (dist > 1e-6) return d / dist;
    uint a = grid[idOf(i)], b = grid[idOf(j)];
    float k = float((a + b) & 1023u);
    float z = 2.0 * frac(k * 0.618034) - 1.0, r = sqrt(max(0.0, 1.0 - z * z));
    float3 dir = float3(r * cos(k * 2.399963), r * sin(k * 2.399963), z);
    return a < b ? dir : -dir;
}

// --------------------------------------------------------------- the passes

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "clear")]
void clearCS(uint3 id : SV_DispatchThreadID)
{
    grid[COUNT + id.x] = 0;
}

// arg: 1 in the first substep of a step, which ages the particles.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "predict")]
void predictCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots) return;
    grid[cellOf(i)] = NOWHERE;
    if (pc.arg != 0 && alive(i)) state[at(POS, i)].w += stepTime();
    if (!alive(i)) return;

    float3 p = state[at(POS, i)].xyz, vel = state[at(VEL, i)].xyz;
    float3 acc = gravity();
    if (turbulence() > 0.0) acc += turbulenceField(p, time()) * turbulence();
    if (forceScale() != 0.0) {
        for (uint f = 0; f < forceCount(); ++f) {
            float absorb = asfloat(dataU(FORCES + f * FORCE_SIZE + 2).z);
            if (absorb > 0.0 && distance(p, dataF(FORCES + f * FORCE_SIZE).xyz) < absorb) {
                kill(i);
                return;
            }
            acc += forceAt(f, p) * forceScale();
        }
    }
    vel = (vel + acc * substep()) * dragFactor();
    float3 to = keptOut(p + vel * substep());
    if (!all(abs(to) < float3(1e8))) {
        kill(i);
        return;
    }
    state[at(PREV, i)].xyz = p;
    state[at(BEFORE, i)] = float4(vel, 0.0);
    state[at(VEL, i)].w = length(vel);
    state[at(POS, i)].xyz = to;

    uint c = cellSlot(cellCoord(to));
    grid[cellOf(i)] = c;
    InterlockedAdd(grid[COUNT + c], 1);
}

// Each cell's first item: sums of the counts, by blocks of 256 cells.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "sumBlocks")]
void sumBlocksCS(uint3 id : SV_DispatchThreadID)
{
    uint sum = 0;
    for (uint k = 0; k < CELLS / BLOCKS; ++k) sum += grid[COUNT + id.x * (CELLS / BLOCKS) + k];
    grid[BLOCK + id.x] = sum;
}

[shader("compute")]
[numthreads(1, 1, 1)]
[Pass("sim", "placeBlocks")]
void placeBlocksCS()
{
    uint sum = 0;
    for (uint b = 0; b < BLOCKS; ++b) {
        uint n = grid[BLOCK + b];
        grid[BLOCK + b] = sum;
        sum += n;
    }
    grid[START + CELLS] = sum;
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "placeCells")]
void placeCellsCS(uint3 id : SV_DispatchThreadID)
{
    uint sum = grid[BLOCK + id.x];
    for (uint k = 0; k < CELLS / BLOCKS; ++k) {
        uint c = id.x * (CELLS / BLOCKS) + k;
        grid[START + c] = sum;
        sum += grid[COUNT + c];
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "scatter")]
void scatterCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots) return;
    uint c = grid[cellOf(i)];
    if (c == NOWHERE) return;
    uint left;
    InterlockedAdd(grid[COUNT + c], uint(-1), left);
    grid[itemAt(grid[START + c] + left - 1)] = i;
}

// The scatter fills a cell in whatever order the threads came. Sums over it
// depend on the order in their last bits, and a splash magnifies those: sort,
// so a simulation repeats itself. Overfull cells are left as they are.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "sortCells")]
void sortCellsCS(uint3 id : SV_DispatchThreadID)
{
    uint first = grid[START + id.x], end = grid[START + id.x + 1];
    if (end - first < 2 || end - first > 64) return;
    for (uint a = first + 1; a < end; ++a) {
        uint v = grid[itemAt(a)];
        uint b = a;
        while (b > first && grid[itemAt(b - 1)] > v) {
            grid[itemAt(b)] = grid[itemAt(b - 1)];
            --b;
        }
        grid[itemAt(b)] = v;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "density")]
void densityCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 p = state[at(POS, i)].xyz;
    float inv = 1.0 / reach();
    float density = POLY6, slopes = 0.0;
    float3 own = float3(0.0);
    int3 home = cellFromSlot(grid[cellOf(i)]);
    for (uint c = 0; c < 27; ++c) {
        Near near = Near(i, home, c);
        for (uint k = 0; k < near.seen(); ++k) {
            uint j = near.get(k);
            if (j == i) continue;
            float3 d = (p - state[at(POS, j)].xyz) * inv;
            float q2 = dot(d, d);
            if (q2 >= 1.0) continue;
            float q = sqrt(q2), a = 1.0 - q2, b = 1.0 - q;
            density += POLY6 * a * a * a;
            float3 g = awayFrom(d, q, i, j) * (-SPIKY * b * b / REST_DENSITY);
            own += g;
            slopes += dot(g, g);
        }
    }
    float crowded = max(0.0, density / REST_DENSITY - 1.0);
    state[at(BEFORE, i)].w = -crowded / (slopes + dot(own, own) + DENSITY_SOFTNESS);
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "spread")]
void spreadCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 p = state[at(POS, i)].xyz;
    float inv = 1.0 / reach();
    float lambda = state[at(BEFORE, i)].w, fastest = state[at(VEL, i)].w;
    float3 shift = float3(0.0);
    int3 home = cellFromSlot(grid[cellOf(i)]);
    for (uint c = 0; c < 27; ++c) {
        Near near = Near(i, home, c);
        for (uint k = 0; k < near.seen(); ++k) {
            uint j = near.get(k);
            if (j == i) continue;
            float3 d = (p - state[at(POS, j)].xyz) * inv;
            float q2 = dot(d, d);
            if (q2 >= 1.0) continue;
            fastest = max(fastest, state[at(VEL, j)].w);
            float q = sqrt(q2), b = 1.0 - q;
            shift += awayFrom(d, q, i, j) * (-SPIKY * b * b / REST_DENSITY * (lambda + state[at(BEFORE, j)].w));
        }
    }
    state[at(SHIFT, i)] = float4(shift * reach(), fastest);
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "contacts")]
void contactsCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 p = state[at(POS, i)].xyz, moved = p - state[at(PREV, i)].xyz;
    float touch = radius() * 2.0, fastest = state[at(VEL, i)].w;
    float3 shift = float3(0.0);
    uint count = 0;
    int3 home = cellFromSlot(grid[cellOf(i)]);
    for (uint c = 0; c < 27; ++c) {
        Near near = Near(i, home, c);
        for (uint k = 0; k < near.seen(); ++k) {
            uint j = near.get(k);
            if (j == i) continue;
            float3 pj = state[at(POS, j)].xyz, d = p - pj;
            float dist = length(d);
            if (dist >= reach()) continue;
            fastest = max(fastest, state[at(VEL, j)].w);
            float3 n = awayFrom(d, dist, i, j);
            if (dist >= touch) {
                if (cohesion() > 0.0) {
                    shift -= n * (0.5 * DYNAMIC_COHESION * cohesion() * (dist - touch));
                    ++count;
                }
                continue;
            }
            float depth = touch - dist;
            shift += n * (0.5 * depth);
            ++count;
            float3 slid = moved - (pj - state[at(PREV, j)].xyz);
            float3 along = slid - n * dot(slid, n);
            float len = length(along);
            if (len > 1e-9) shift -= along * (0.5 * min(1.0, friction() * depth / len));
        }
    }
    state[at(SHIFT, i)] = float4(count > 0 ? shift * (CONTACT_RELAX / float(count)) : float3(0.0), fastest);
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "apply")]
void applyCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 shift = state[at(SHIFT, i)].xyz;
    float len = length(shift), most = radius() * MAX_CORRECTION;
    if (len > most) shift *= most / len;
    state[at(POS, i)].xyz = keptOut(state[at(POS, i)].xyz + shift);
}

[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "speed")]
void speedCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 vel = (state[at(POS, i)].xyz - state[at(PREV, i)].xyz) / substep();
    float len = length(vel);
    float most = max(state[at(SHIFT, i)].w, radius() * PUSH_SPEED) + pressure();
    if (len > most) vel *= most / len;
    float grown = clamp(state[at(POS, i)].w / NEWBORN, 0.0, 1.0);
    vel = lerp(state[at(BEFORE, i)].xyz, vel, grown);
    state[at(VEL, i)].xyz = vel;
}

// Works out the new velocity and age; settle writes them, once every
// neighbour has read the old ones.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "touch")]
void touchCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float3 p = state[at(POS, i)].xyz, mine = state[at(VEL, i)].xyz, before = state[at(BEFORE, i)].xyz;
    float3 mixed = float3(0.0), pull = float3(0.0), bounced = float3(0.0);
    bool touching = false, liquid = fluid();
    int3 home = cellFromSlot(grid[cellOf(i)]);
    for (uint c = 0; c < 27; ++c) {
        Near near = Near(i, home, c);
        for (uint k = 0; k < near.seen(); ++k) {
            uint j = near.get(k);
            if (j == i) continue;
            float3 d = p - state[at(POS, j)].xyz;
            float dist = length(d);
            if (liquid) {
                float q = dist / reach();
                if (q >= 1.0) continue;
                float a = 1.0 - q * q;
                mixed += (state[at(VEL, j)].xyz - mine) * (POLY6 * a * a * a / REST_DENSITY);
                if (q > 0.5) pull -= d * ((q - 0.5) * (1.0 - q) * 16.0 / dist);
            } else {
                if (dist >= radius() * 2.04) continue;
                touching = true;
                float3 n = awayFrom(d, dist, i, j);
                float hit = -dot(before - state[at(BEFORE, j)].xyz, n);
                if (hit < IMPACT_SPEED) continue;
                float lacks = bounce() * hit - dot(mine - state[at(VEL, j)].xyz, n);
                if (lacks > 0.0) bounced += n * (0.5 * lacks);
            }
        }
    }
    float3 vel = mine + (liquid ? mixed * viscous() + pull * (cohesion() * FLUID_COHESION * substep()) : bounced);

    float age = state[at(POS, i)].w, life = state[at(PREV, i)].w;
    for (uint c = 0; c < colliderCount(); ++c) {
        Hit h = colliderHit(c, p);
        if (h.dist >= radius() * 1.02) continue;
        touching = true;
        float4 feel = dataF(colliderAt(c) + 4);  // y: bounce, z: friction, w: lifetime loss
        float hit = -dot(before, h.normal), vn = dot(vel, h.normal);
        float3 vt = vel - h.normal * vn;
        if (hit > IMPACT_SPEED) vn = max(vn, feel.y * hit);
        vel = vt * pow(max(1.0 - feel.z, 0.0), share()) + h.normal * vn;
        if (feel.w >= 1.0) age = life;
        else if (hit > IMPACT_SPEED) age += feel.w * life;
    }
    if (!liquid && touching && length(vel) < radius() * SLEEP_SPEED) vel = float3(0.0);
    state[at(SHIFT, i)] = float4(vel, age);
}

// arg: 1 in the last substep of a step, which turns the particles.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "settle")]
void settleCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots || !alive(i)) return;
    float4 now = state[at(SHIFT, i)];
    // A dynamic particle at rest stays where the substep found it.
    if (!fluid() && all(now.xyz == float3(0.0))) state[at(POS, i)].xyz = state[at(PREV, i)].xyz;
    state[at(POS, i)].w = now.w;
    state[at(VEL, i)].xyz = now.xyz;
    if (pc.arg != 0) {
        float turn = curveAt(curves(), 1, now.w / state[at(PREV, i)].w).z;
        state[at(INFO, i)].y += state[at(INFO, i)].z * turn * stepTime() * min(1.0, length(now.xyz) / SPIN_SPEED);
    }
}

// Block: position and age; velocity and life; size, rotation, spin; slot, id.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "spawn")]
void spawnCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= spawnCount()) return;
    uint k = spawnAt(id.x);
    float4 a = dataF(k), b = dataF(k + 1), c = dataF(k + 2);
    uint2 who = dataU(k + 3).xy;
    uint i = who.x;
    state[at(POS, i)] = a;
    state[at(PREV, i)] = float4(a.xyz, b.w);
    state[at(VEL, i)] = float4(b.xyz, length(b.xyz));
    state[at(BEFORE, i)] = float4(b.xyz, 0.0);
    state[at(SHIFT, i)] = float4(0.0);
    state[at(INFO, i)] = float4(c.xyz, 0.0);
    grid[idOf(i)] = who.y;
}

// ------------------------------------------------------------ the look block

static const uint MESH = 1;    // instances turn by a quaternion
static const uint SORTED = 2;  // back to front, by the grid's arrays
static const uint SPLIT = 4;   // the solid ones apart, first

float3 lookPos(float3 p) { return float3(dot(dataF(0), float4(p, 1.0)), dot(dataF(1), float4(p, 1.0)), dot(dataF(2), float4(p, 1.0))); }
float3 lookDir(float3 v) { return float3(dot(dataF(0).xyz, v), dot(dataF(1).xyz, v), dot(dataF(2).xyz, v)); }
float3 lookUp() { return dataF(3).xyz; }
uint lookOrient() { return dataU(3).w; }
uint lookTiles() { return dataU(4).x; }
uint lookFlip() { return dataU(4).y; }
float lookFps() { return dataF(4).z; }
uint lookFlags() { return dataU(4).w; }
float3 lookEye() { return dataF(5).xyz; }
uint lookCurves() { return dataU(5).w; }

bool lookSolid(uint i)
{
    return curveAt(lookCurves(), 0, state[at(POS, i)].w / state[at(PREV, i)].w).w >= 0.999;
}

// Files the living particles by distance, farthest first; then the grid's
// passes order them as they order cells. The solid ones take the first half.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "file")]
void fileCS(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= pc.slots) return;
    grid[cellOf(i)] = NOWHERE;
    if (!alive(i)) return;
    float3 d = lookPos(state[at(POS, i)].xyz) - lookEye();
    uint half = (lookFlags() & SPLIT) != 0 ? CELLS / 2 : CELLS;
    float far = saturate((log2(max(dot(d, d), 1e-12)) + 20.0) / 40.0);
    uint c = half - 1 - min(uint(far * float(half)), half - 1);
    if (half < CELLS && !lookSolid(i)) c += half;
    grid[cellOf(i)] = c;
    InterlockedAdd(grid[COUNT + c], 1);
}

float particleRandom(uint id, uint channel)
{
    uint h = id * 0x9E3779B1u + channel * 0x85EBCA77u + 0x165667B1u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return float(h >> 8) * (1.0 / 16777216.0);
}

float4 quatMul(float4 a, float4 b)
{
    return float4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}
float4 quatTurn(float angle, float3 axis) { return float4(axis * sin(angle * 0.5), cos(angle * 0.5)); }
float4 quatFromUp(float3 d)
{
    if (d.y < -0.9999) return float4(1.0, 0.0, 0.0, 0.0);
    return normalize(float4(d.z, 0.0, -d.x, 1.0 + d.y));
}

// meshParticleRotation() in particles.cpp
float4 meshTurn(uint orient, float3 vel, float degrees, uint id, float3 up)
{
    float angle = degrees * (TAU / 360.0);
    if (orient == 0) {
        float y = particleRandom(id, 1) * 2.0 - 1.0, a = particleRandom(id, 2) * TAU;
        float r = sqrt(max(0.0, 1.0 - y * y));
        return quatTurn(angle, float3(r * cos(a), y, r * sin(a)));
    }
    float4 spun = quatTurn(angle, float3(0.0, 1.0, 0.0));
    if (orient == 1) {
        float speed = length(vel);
        return quatMul(quatFromUp(speed > 1e-5 ? vel / speed : up), spun);
    }
    if (orient == 2) return quatMul(quatMul(quatFromUp(up), spun), float4(-0.5, -0.5, -0.5, 0.5));
    return quatMul(quatFromUp(up), spun);
}

Instance nothing()
{
    Instance o;
    o.posSize = o.color = o.velRot = o.extra = float4(0.0);
    return o;
}

// ParticleSystem::visuals() and what Renderer3D makes of it.
Instance looks(uint i)
{
    float age = state[at(POS, i)].w, a = saturate(age / state[at(PREV, i)].w);
    float4 info = state[at(INFO, i)], curve = curveAt(lookCurves(), 1, a);
    float3 vel = lookDir(state[at(VEL, i)].xyz);
    uint id = grid[idOf(i)], tiles = lookTiles();
    float frame = 0.0;
    if (tiles > 1) {
        float n = float(tiles);
        if (lookFlip() == 0) frame = a * n;
        else if (lookFlip() == 1) frame = particleRandom(id, 3) * n;
        else frame = fmod(max(0.0, age * lookFps()), n);
        frame = clamp(floor(frame), 0.0, n - 1.0);
    }
    Instance o;
    o.posSize = float4(lookPos(state[at(POS, i)].xyz), max(0.0, curve.x * info.x));
    o.color = curveAt(lookCurves(), 0, a);
    o.velRot = (lookFlags() & MESH) != 0 ? meshTurn(lookOrient(), vel, info.y, id, lookUp()) : float4(vel, info.y);
    o.extra = float4(frame, saturate(curve.y), particleRandom(id, 0), 0.0);
    return o;
}

// Every slot gets an instance, the dead ones of no size. Split, the solid
// ones are in the first `capacity` instances and the rest in the next.
[shader("compute")]
[numthreads(64, 1, 1)]
[Pass("sim", "look")]
void lookCS(uint3 id : SV_DispatchThreadID)
{
    uint k = id.x;
    if (k >= pc.slots) return;
    if ((lookFlags() & SORTED) == 0) {
        if (alive(k)) instances[k] = looks(k);
        else instances[k] = nothing();
        return;
    }
    uint all = grid[START + CELLS];
    if ((lookFlags() & SPLIT) == 0) {
        if (k < all) instances[k] = looks(grid[itemAt(k)]);
        else instances[k] = nothing();
        return;
    }
    uint solid = grid[START + CELLS / 2];
    if (k < solid) instances[k] = looks(grid[itemAt(k)]);
    else instances[k] = nothing();
    if (solid + k < all) instances[pc.capacity + k] = looks(grid[itemAt(solid + k)]);
    else instances[pc.capacity + k] = nothing();
}
