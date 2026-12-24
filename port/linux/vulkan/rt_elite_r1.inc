/* Include after rtm_subpart_pn_refine_ex. Call only for a validated standard
 * Elite bind-space subpart. Near only. 1 commits, 0 leaves input untouched.
 * Head profiles 2 and 3, arms 1. No welding across UV seams or joints. */
struct elite_edge_r1
{
    uint32_t lo, hi, face, corner;
};

static int elite_edge_order_r1(const void *pa, const void *pb)
{
    const struct elite_edge_r1 *a = pa, *b = pb;
    if (a->lo != b->lo)
        return a->lo < b->lo ? -1 : 1;
    if (a->hi != b->hi)
        return a->hi < b->hi ? -1 : 1;
    return 0;
}

static int elite_split_pass_r1(struct rtm_subpart_d *s, unsigned profile, unsigned limit)
{
    const uint32_t n = s->tcount;
    struct elite_edge_r1 *edges = malloc(3u * n * sizeof(*edges));
    unsigned char *used = calloc(n, 1);
    int ok = 0;
    if (!edges || !used || !rtm_subpart_reserve(s, s->vcount + n, 2u * n))
        goto done;
    for (unsigned i = 0; i < n; ++i)
    {
        const uint32_t *t = s->tris + 3 * i;
        for (unsigned j = 0; j < 3; ++j)
        {
            uint32_t a = t[j], b = t[(j + 1) % 3];
            if (a >= s->vcount || a == b)
                goto done;
            edges[i * 3 + j] = (struct elite_edge_r1){a < b ? a : b, a < b ? b : a, i, j};
        }
    }
    qsort(edges, 3u * n, sizeof(*edges), elite_edge_order_r1);
    for (unsigned k = 0, end; k < 3u * n; k = end)
    {
        const struct elite_edge_r1 *e = edges + k;
        for (end = k + 1; end < 3u * n && edges[end].lo == e->lo && edges[end].hi == e->hi; ++end)
        {
        }
        if (end != k + 2 || used[e[0].face] || used[e[1].face])
            continue;
        const struct rt_refine_vert_d *a = s->verts + e->lo, *b = s->verts + e->hi;
        /* Only a common, exactly preserved skin transform may bend. */
        if (!rtm_skin_equal(a, b) || a->n0 < 0 || a->n0 >= s->max_nodes)
            continue;
        if (profile == 1)
        {
            if ((a->n0 != 13 && a->n0 != 16) || a->p[2] < .482 || b->p[2] < .482)
                continue;
        }
        else if (a->n0 != 17 && (a->n0 < 22 || a->n0 > 25))
            continue;
        double delta[3], face[2][3];
        v3_sub(b->p, a->p, delta);
        double len = v3_len(delta), nd = v3_dot(a->n, b->n);
        if (len < .003 || nd < .26 || nd > .9998)
            continue;
        uint32_t c[2][3];
        for (int f = 0; f < 2; f++)
        {
            for (int j = 0; j < 3; j++)
                c[f][j] = s->tris[3 * e[f].face + (e[f].corner + j) % 3];
            v3_tri_area(s->verts[c[f][0]].p, s->verts[c[f][1]].p, s->verts[c[f][2]].p, face[f]);
        }
        if (c[0][0] != c[1][1] || v3_unit(face[0]) < 1.e-12 || v3_unit(face[1]) < 1.e-12 ||
            v3_dot(face[0], face[1]) < .61)
            continue;
        double lo = v3_dot(delta, a->n), hi = v3_dot(delta, b->n);
        /* Convex arcs only. Retain sharp blades, recessed cuts and open borders. */
        if (hi - lo < .06 * len)
            continue;
        double bend[3];
        for (int j = 0; j < 3; j++)
            bend[j] = .125 * (hi * b->n[j] - lo * a->n[j]);
        double size = v3_len(bend);
        if (size < .000025)
            continue;
        double cap = fmin(.085 * len, a->n0 >= 22 ? .00072 : .0021);
        struct rt_refine_vert_d m = *a;
        for (int j = 0; j < 3; j++)
        {
            m.p[j] = .5 * (a->p[j] + b->p[j]) + bend[j] * fmin(1., cap / size);
            m.n[j] = a->n[j] + b->n[j];
            m.t[j] = a->t[j] + b->t[j];
            m.b[j] = a->b[j] + b->b[j];
        }
        for (int j = 0; j < 2; j++)
            m.uv[j] = .5 * (a->uv[j] + b->uv[j]);
        if (v3_unit(m.n) < 1.e-8)
            continue;
        rtm_vert_reorth_tbn(&m, m.n);
        int valid = 1;
        for (int f = 0; f < 2; f++)
        {
            double h[3];
            const double *tip = s->verts[c[f][2]].p;
            v3_tri_area(s->verts[c[f][0]].p, m.p, tip, h);
            if (v3_unit(h) < 1.e-12 || v3_dot(face[f], h) < .88)
                valid = 0;
            v3_tri_area(m.p, s->verts[c[f][1]].p, tip, h);
            if (v3_unit(h) < 1.e-12 || v3_dot(face[f], h) < .88)
                valid = 0;
        }
        if (!valid)
            continue;
        if (s->tcount + 2 > limit)
            goto done;
        uint32_t mid = s->vcount++;
        s->verts[mid] = m;
        for (int f = 0; f < 2; f++)
        {
            uint32_t *t = s->tris + 3 * e[f].face, *q = s->tris + 3 * s->tcount++;
            used[e[f].face] = 1;
            t[0] = c[f][0];
            t[1] = mid;
            t[2] = c[f][2];
            q[0] = mid;
            q[1] = c[f][1];
            q[2] = c[f][2];
        }
    }
    ok = 1;
done:
    free(edges);
    free(used);
    return ok;
}

static int rtm_elite_r1(struct rtm_subpart_d *sp, unsigned profile, int tier, unsigned max_tris)
{
    if (!sp || !sp->verts || !sp->tris || tier != 0 || profile < 1 || profile > 3 || sp->vcount < 3 ||
        sp->vcount > 4096 || !sp->tcount || sp->tcount > 1024 || max_tris <= sp->tcount || sp->max_nodes < 26)
        return 0;
    for (unsigned i = 0; i < sp->vcount; i++)
    {
        const struct rt_refine_vert_d *v = sp->verts + i;
        if (v->n0 < 0 || v->n0 >= sp->max_nodes || v->n1 >= sp->max_nodes || !isfinite(v->w0 + v->w1) ||
            v->w0 < 0 || v->w1 < 0 || (v->w1 > 0 && v->n1 < 0) || fabs(v->w0 + v->w1 - 1.) > 1.e-6 ||
            !isfinite(v->uv[0] + v->uv[1]))
            return 0;
        for (unsigned j = 0; j < 3; j++)
            if (!isfinite(v->p[j] + v->n[j] + v->t[j] + v->b[j]))
                return 0;
    }
    struct rtm_subpart_d work = *sp;
    work.verts = NULL;
    work.tris = NULL;
    work.vcap = work.tcap = 0;
    if (!rtm_subpart_reserve(&work, sp->vcount, sp->tcount))
        goto fail;
    memcpy(work.verts, sp->verts, sp->vcount * sizeof(*sp->verts));
    memcpy(work.tris, sp->tris, 3 * sp->tcount * sizeof(*sp->tris));
    for (int pass = 0; pass < 3; pass++)
        if (!elite_split_pass_r1(&work, profile, max_tris))
            goto fail;
    if (work.tcount == sp->tcount)
        goto fail;
    rtm_subpart_free(sp);
    *sp = work;
    return 1;
fail:
    rtm_subpart_free(&work);
    return 0;
}
