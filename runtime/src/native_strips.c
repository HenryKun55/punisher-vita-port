/* Native versions of the strip loops of 0x0051C8F0 (draws a skinned mesh) and the
 * report of the vertex patches of 0x0052EC50.
 *
 * 0x0051C8F0 draws each render group of a mesh (ebp, group+0x20 first piece,
 * group+0x24 piece count; pieces at mesh+8, 20 bytes: first strip, strip count;
 * strips at mesh+0x10, 12 bytes: start index, index count) with one
 * DrawIndexedPrimitive per strip:
 *   for p in [group+0x20, group+0x20 + group+0x24):
 *     for s in [0, piece p count):
 *       if !soft: 0x0051BBC0(&local 0x8C, first + s)  (per-strip bones, hardware path)
 *       DrawIndexedPrimitive(dev, TRIANGLESTRIP, 0, mesh+0x38 / 44, start, count - 2)
 * twice: 0x0051CCF7..0x0051CDC3 (counter at esp+0x14, piece offset at esp+0x18)
 * and 0x0051CE20..0x0051CEE0 (a second pass, counter in ebx, entered with the
 * arguments of 0x005183B0 still pushed). With the software
 * skinning ("soft", byte esp+0x13, set when the device has fewer than 4 blend
 * matrices: always here) nothing runs between the calls, so the native version
 * hands the whole run to d3d_draw_strips, which records it as one triangle list
 * (~700 strips a mesh: ~5000 of the ~5300 draws a frame in the first mission).
 * The registers but ebp and esp are dead at both continuations; the locals the
 * loops leave (esp+0x14/0x18) are rewritten before they are read again; ebp is
 * the group (esp+0x34) at both.
 *
 * 0x0052EC50, once a frame: Locks the vertex buffers of a list of meshes, writes
 * a list of (pointer, x, y, z) patches into them (count at 0x00C93620, entries
 * of 16 bytes at 0x00C81610), Unlocks. The patched positions are in the skinned
 * vertex buffers the render thread reads mirrors of; generated code does not
 * report its stores, so the hook at 0x0052ED4D (after the writes, before the
 * Unlocks) reports them (d3d_mem_written) and never takes over. */
#include "recomp.h"
#include "runtime.h"

#include <stdlib.h>

int rt_native_static(void);
int d3d_draw_strips(uint32_t devobj, uint32_t min, uint32_t nv, const uint32_t key[3], const uint32_t (*strips)[2],
                    uint32_t n);

#define DEVICE 0x00913C48u

static uint32_t (*strip_buf)[2];
static uint32_t strip_cap;

/* The strips of the pieces [first, first + count) of the mesh, drawn. 0: run
 * the game's loop. */
static int draw_group_of(uint32_t mesh, uint32_t vsize, uint32_t first, uint32_t count);

static int draw_group(Ctx *c, uint32_t esp, uint32_t first, uint32_t count)
{
    (void)c;
    if (!g_mem[esp + 0x13u])   /* hardware skinning: bones set per strip */
        return 0;
    return draw_group_of(RD32(esp + 0x88u), 44u, first, count);
}

static int draw_group_of(uint32_t mesh, uint32_t vsize, uint32_t first, uint32_t count)
{
    /* The list d3d8.c keeps for this run of pieces, if any (the strips are the
     * mesh's static data); otherwise the strips. */
    const uint32_t key[3] = { mesh, first, count };
    const int kept = d3d_draw_strips(RD32(DEVICE), 0, RD32(mesh + 0x38u) / vsize, key, NULL, 0);
    if (kept >= 0)
        return kept;
    const uint32_t pieces = RD32(mesh + 8u), strips = RD32(mesh + 0x10u);
    uint32_t n = 0;
    for (uint32_t p = first; (int32_t)p < (int32_t)(first + count); p++)
        n += (int32_t)RD32(pieces + 20u * p + 4u) > 0 ? RD32(pieces + 20u * p + 4u) : 0u;
    if (n > strip_cap) {
        strip_cap = n + 1024u;
        strip_buf = realloc(strip_buf, strip_cap * sizeof(*strip_buf));
    }
    uint32_t k = 0;
    for (uint32_t p = first; (int32_t)p < (int32_t)(first + count); p++) {
        const uint32_t s0 = RD32(pieces + 20u * p);
        const int32_t ns = (int32_t)RD32(pieces + 20u * p + 4u);
        for (int32_t s = 0; s < ns; s++) {
            const uint32_t e = strips + 12u * (s0 + (uint32_t)s);
            strip_buf[k][0] = RD32(e);
            strip_buf[k][1] = RD32(e + 4u) - 2u;
            k++;
        }
    }
    return d3d_draw_strips(RD32(DEVICE), 0, RD32(mesh + 0x38u) / vsize, key, (const uint32_t (*)[2])strip_buf, k);
}

/* 0x0051CCF7 -> 0x0051CDC3 */
int rt_block_strips1(Ctx *c)
{
    if (!rt_native_on())
        return 0;
    const uint32_t esp = c->r[4], grp = c->r[5];
    const uint32_t first = RD32(grp + 0x20u), count = RD32(grp + 0x24u);
    if (!draw_group(c, esp, first, count))
        return 0;
    const uint32_t end = first + count;
    if ((int32_t)first < (int32_t)end) {   /* the locals as the loop leaves them */
        WR32(esp + 0x14u, end);
        WR32(esp + 0x18u, 20u * end);
    } else {
        WR32(esp + 0x14u, first);
    }
    return 1;
}

/* 0x0051CE20 -> 0x0051CEE0 (the 6 arguments of the call before are still on the
 * stack: the loop's `add esp, 0x18` comes after its first loads) */
int rt_block_strips2(Ctx *c)
{
    if (!rt_native_on())
        return 0;
    const uint32_t esp = c->r[4] + 0x18u, grp = c->r[5];
    const uint32_t first = RD32(grp + 0x20u), count = RD32(grp + 0x24u);
    if (!draw_group(c, esp, first, count))
        return 0;
    const uint32_t end = first + count;
    c->r[3] = (int32_t)first < (int32_t)end ? end : first;   /* ebx: the counter */
    if ((int32_t)first < (int32_t)end)
        WR32(esp + 0x18u, 20u * end);
    c->r[5] = RD32(esp + 0x34u);
    c->r[4] = esp;
    return 1;
}

/* The static meshes of 0x0051C2D0 (foliage, rocks: vertices of 32 bytes): the same
 * loops, one DrawIndexedPrimitive(TRIANGLESTRIP, 0, mesh+0x38 / 32, start, count - 2)
 * per strip of each piece of the group (ebp, [esp+0x24]; mesh [esp+0x40]), twice
 * (two passes, the second behind a check of the shader table [esi+8] == 0xff),
 * with nothing between the calls. In the jungle (mission 9) they were 822 of the
 * ~1530 draws of a frame, strips of 2 triangles. The registers and locals are left
 * as the loops leave them: esi, edi, ebx, ebp and ecx reloaded from the frame,
 * [esp+0x10] / [esp+0x14] the piece offset (20 bytes each) and the counter. */
static int static_group(Ctx *c, uint32_t esp, int second)
{
    if (!rt_native_static())
        return 0;
    const uint32_t grp = RD32(esp + 0x24u);
    const uint32_t first = RD32(grp + 0x20u), count = RD32(grp + 0x24u);
    if (!draw_group_of(RD32(esp + 0x40u), 32u, first, count))
        return 0;
    const uint32_t end = first + count;
    const int ran = (int32_t)first < (int32_t)end;
    c->r[1] = RD32(esp + 0x40u);   /* ecx */
    if (ran) {
        WR32(esp + 0x14u, end);
        WR32(esp + 0x10u, 20u * end);
        c->r[6] = RD32(esp + 0xC4u);   /* esi */
        c->r[7] = RD32(esp + 0x18u);   /* edi */
        c->r[3] = RD32(esp + 0x28u);   /* ebx */
        c->r[5] = grp;                 /* ebp */
        c->r[0] = second ? end : 20u * end;
        c->r[2] = second ? 20u * end : end;
    } else {
        WR32(esp + 0x14u, first);
        c->r[0] = second ? first : end;
        c->r[2] = second ? end : first;
    }
    return 1;
}

/* 0x0051C4D5 -> 0x0051C574 (first pass), 0x0051C5C6 -> 0x0051C667 (second) */
int rt_block_static1(Ctx *c) { return static_group(c, c->r[4], 0); }
int rt_block_static2(Ctx *c) { return static_group(c, c->r[4], 1); }

/* 0x0052ED4D (never takes over): report the patches just written. */
int rt_block_patches(Ctx *c)
{
    (void)c;
    const uint32_t n = RD32(0x00C93620u);
    for (uint32_t i = 0; i < n && i < 0x100000u; i++)
        RT_REPORT_WRITE(RD32(0x00C81610u + 16u * i), 12u);
    return 0;
}
