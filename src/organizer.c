// Drawer Organizer: a SolidCraft panel plugin that lays out tool bins on a grid in a drawer.
//
// The layout (drawer, grid, clearances and the list of bins) is kept in the design through
// storage.get / storage.set. Every change regenerates the bins as ordinary SolidCraft features
// inside one timeline folder ("Drawer Organizer"), so the result is one undo step and the
// design rebuilds without the plugin installed.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "gen/panel_plugin.h"

typedef craft_plugin_types_plugin_error_t perr_t;
typedef panel_plugin_string_t str_t;

#define MAX_BINS 256
#define FOLDER_NAME "Drawer Organizer"
#define PANEL "organizer"

// ---------------------------------------------------------------------------------------------
// Small helpers

static str_t S(const char *s) {
    str_t r;
    panel_plugin_string_dup(&r, s);
    return r;
}

static char *cstr(const str_t *s) {
    char *r = malloc(s->len + 1);
    memcpy(r, s->ptr, s->len);
    r[s->len] = 0;
    return r;
}

static panel_plugin_option_string_t SOME(const char *s) {
    panel_plugin_option_string_t o = {.is_some = true};
    panel_plugin_string_dup(&o.val, s);
    return o;
}

static panel_plugin_option_string_t NONE(void) {
    panel_plugin_option_string_t o = {.is_some = false};
    return o;
}

static void set_invalid(perr_t *err, const char *field, const char *reason) {
    err->tag = CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_INVALID_INPUT;
    err->val.invalid_input.field = S(field);
    err->val.invalid_input.reason = S(reason);
}


// Text of a command error, for status messages.
static const char *err_text(const perr_t *e) {
    static char buf[512];
    const str_t *s = NULL;
    switch (e->tag) {
    case CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_COMMAND_FAILED: s = &e->val.command_failed.reason; break;
    case CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_INVALID_INPUT: s = &e->val.invalid_input.reason; break;
    case CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_PERMISSION_DENIED: s = &e->val.permission_denied; break;
    case CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_LIMIT_EXCEEDED: s = &e->val.limit_exceeded; break;
    default: return "error";
    }
    size_t n = s->len < sizeof(buf) - 1 ? s->len : sizeof(buf) - 1;
    memcpy(buf, s->ptr, n);
    buf[n] = 0;
    return buf;
}

// Errors that must stop the run (anything but an ordinary command failure).
static bool fatal(const perr_t *e) { return e->tag != CRAFT_PLUGIN_TYPES_PLUGIN_ERROR_COMMAND_FAILED; }

// Run an app command. `args` is consumed. On success `*out` (if given) receives the parsed reply.
static bool run(const char *command, cJSON *args, cJSON **out, perr_t *err) {
    char *text = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    str_t cmd = S(command), a = S(text);
    free(text);
    str_t ret = {0};
    bool ok = craft_plugin_commands_run(&cmd, &a, &ret, err);
    if (!ok) return false;
    if (out) {
        char *r = cstr(&ret);
        *out = cJSON_Parse(r);
        free(r);
        if (!*out) *out = cJSON_CreateObject();
    }
    return true;
}

static double num(const cJSON *o, const char *key, double dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : dflt;
}

static bool flag(const cJSON *o, const char *key, bool dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v);
    return dflt;
}

static cJSON *arr3(double x, double y, double z) {
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(x));
    cJSON_AddItemToArray(a, cJSON_CreateNumber(y));
    cJSON_AddItemToArray(a, cJSON_CreateNumber(z));
    return a;
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------------------------------------------------------------------------------------------
// The layout

typedef struct {
    char id[16];
    int x, y, w, d;
    double scoop;
    char status[96];
    bool built;
    bool parked; // no room for it: kept in the list, left out of the drawer
    double grams;
} bin_t;

typedef struct {
    double drawer_w, drawer_d, drawer_h;
    int grid_x, grid_y;
    double clearance, top_gap, wall, floor_t, corner_r, drawer_wall;
    bool show_drawer, show_free, auto_arrange, show_grid;
    char material[8];
    double filament_d, price_kg;
    char currency[8];
    double total_g, total_m;
    bin_t bins[MAX_BINS];
    int nbins;
    char sel[16];
    int next;
    int folder; // timeline folder of the generated features, -1 when none
    bool dirty; // edited in the panel since the last rebuild
    // derived
    int used, free_cells, problems;
} layout_t;

static void defaults(layout_t *L) {
    memset(L, 0, sizeof(*L));
    L->drawer_w = 400; L->drawer_d = 500; L->drawer_h = 75;
    L->grid_x = 10; L->grid_y = 10;
    L->clearance = 0.5; L->top_gap = 3; L->wall = 1.6; L->floor_t = 1.6; L->corner_r = 2; L->drawer_wall = 6;
    L->show_drawer = true; L->show_free = true; L->auto_arrange = true; L->show_grid = true;
    strcpy(L->material, "PLA"); L->filament_d = 1.75; L->price_kg = 20; strcpy(L->currency, "$");
    L->folder = -1;
    // An example layout that fills the 10 x 10 grid.
    const int ex[6][5] = {{0, 0, 2, 8, 10}, {2, 0, 2, 8, 10}, {4, 0, 6, 4, 0}, {4, 4, 3, 4, 10}, {7, 4, 3, 4, 10}, {0, 8, 10, 2, 0}};
    for (int i = 0; i < 6; i++) {
        bin_t *b = &L->bins[i];
        snprintf(b->id, sizeof b->id, "B%d", i + 1);
        b->x = ex[i][0]; b->y = ex[i][1]; b->w = ex[i][2]; b->d = ex[i][3]; b->scoop = ex[i][4];
    }
    L->nbins = 6;
    L->next = 7;
    strcpy(L->sel, "B1");
}

static void sanitize(layout_t *L) {
    L->drawer_w = clampd(L->drawer_w, 20, 5000);
    L->drawer_d = clampd(L->drawer_d, 20, 5000);
    L->drawer_h = clampd(L->drawer_h, 5, 1000);
    if (L->grid_x < 1) L->grid_x = 1;
    if (L->grid_y < 1) L->grid_y = 1;
    if (L->grid_x > 100) L->grid_x = 100;
    if (L->grid_y > 100) L->grid_y = 100;
    L->clearance = clampd(L->clearance, 0, 10);
    L->top_gap = clampd(L->top_gap, 0, L->drawer_h - 2);
    L->wall = clampd(L->wall, 0.4, 20);
    L->floor_t = clampd(L->floor_t, 0.4, 50);
    L->corner_r = clampd(L->corner_r, 0, 10000); // any size: each bin caps it at fully rounded ends
    L->drawer_wall = clampd(L->drawer_wall, 0.5, 50);
    L->filament_d = clampd(L->filament_d, 1.0, 3.5);
    L->price_kg = clampd(L->price_kg, 0, 10000);
    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
        if (b->w < 1) b->w = 1;
        if (b->d < 1) b->d = 1;
        if (b->x < 0) b->x = 0;
        if (b->y < 0) b->y = 0;
        if (b->scoop < 0) b->scoop = 0;
    }
}

static void load(layout_t *L, perr_t *err, bool *ok) {
    cJSON *reply = NULL;
    *ok = run("storage.get", cJSON_CreateObject(), &reply, err);
    if (!*ok) return;
    const cJSON *doc = cJSON_GetObjectItemCaseSensitive(reply, "document");
    defaults(L);
    if (!cJSON_IsObject(doc)) { cJSON_Delete(reply); return; }
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(doc, "settings");
    if (cJSON_IsObject(s)) {
        L->drawer_w = num(s, "drawer_w", L->drawer_w);
        L->drawer_d = num(s, "drawer_d", L->drawer_d);
        L->drawer_h = num(s, "drawer_h", L->drawer_h);
        L->grid_x = (int)lround(num(s, "grid_x", L->grid_x));
        L->grid_y = (int)lround(num(s, "grid_y", L->grid_y));
        L->clearance = num(s, "clearance", L->clearance);
        L->top_gap = num(s, "top_gap", L->top_gap);
        L->wall = num(s, "wall", L->wall);
        L->floor_t = num(s, "floor", L->wall);
        L->corner_r = num(s, "corner_r", L->corner_r);
        L->drawer_wall = num(s, "drawer_wall", L->drawer_wall);
        L->show_drawer = flag(s, "show_drawer", L->show_drawer);
        L->show_free = flag(s, "show_free", L->show_free);
        L->auto_arrange = flag(s, "auto_arrange", L->auto_arrange);
        L->show_grid = flag(s, "show_grid", L->show_grid);
        const cJSON *mat = cJSON_GetObjectItemCaseSensitive(s, "material");
        if (cJSON_IsString(mat)) snprintf(L->material, sizeof L->material, "%s", mat->valuestring);
        L->filament_d = num(s, "filament_d", L->filament_d);
        L->price_kg = num(s, "price_kg", L->price_kg);
        const cJSON *cur = cJSON_GetObjectItemCaseSensitive(s, "currency");
        if (cJSON_IsString(cur)) snprintf(L->currency, sizeof L->currency, "%s", cur->valuestring);
    }
    const cJSON *bins = cJSON_GetObjectItemCaseSensitive(doc, "bins");
    if (cJSON_IsArray(bins)) {
        L->nbins = 0;
        const cJSON *b;
        cJSON_ArrayForEach(b, bins) {
            if (L->nbins >= MAX_BINS) break;
            bin_t *d = &L->bins[L->nbins++];
            memset(d, 0, sizeof *d);
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(b, "id");
            snprintf(d->id, sizeof d->id, "%s", cJSON_IsString(id) ? id->valuestring : "B?");
            d->x = (int)lround(num(b, "x", 0));
            d->y = (int)lround(num(b, "y", 0));
            d->w = (int)lround(num(b, "w", 1));
            d->d = (int)lround(num(b, "d", 1));
            d->scoop = num(b, "scoop", 0);
            d->parked = flag(b, "parked", false);
        }
    }
    const cJSON *sel = cJSON_GetObjectItemCaseSensitive(doc, "selected");
    L->sel[0] = 0;
    if (cJSON_IsString(sel)) snprintf(L->sel, sizeof L->sel, "%s", sel->valuestring);
    L->next = (int)num(doc, "next", L->nbins + 1);
    L->folder = (int)num(doc, "folder", -1);
    L->dirty = flag(doc, "dirty", false);
    cJSON_Delete(reply);
}

static bool save(const layout_t *L, perr_t *err) {
    cJSON *doc = cJSON_CreateObject();
    cJSON *s = cJSON_AddObjectToObject(doc, "settings");
    cJSON_AddNumberToObject(s, "drawer_w", L->drawer_w);
    cJSON_AddNumberToObject(s, "drawer_d", L->drawer_d);
    cJSON_AddNumberToObject(s, "drawer_h", L->drawer_h);
    cJSON_AddNumberToObject(s, "grid_x", L->grid_x);
    cJSON_AddNumberToObject(s, "grid_y", L->grid_y);
    cJSON_AddNumberToObject(s, "clearance", L->clearance);
    cJSON_AddNumberToObject(s, "top_gap", L->top_gap);
    cJSON_AddNumberToObject(s, "wall", L->wall);
    cJSON_AddNumberToObject(s, "floor", L->floor_t);
    cJSON_AddNumberToObject(s, "corner_r", L->corner_r);
    cJSON_AddNumberToObject(s, "drawer_wall", L->drawer_wall);
    cJSON_AddBoolToObject(s, "show_drawer", L->show_drawer);
    cJSON_AddBoolToObject(s, "show_free", L->show_free);
    cJSON_AddBoolToObject(s, "auto_arrange", L->auto_arrange);
    cJSON_AddBoolToObject(s, "show_grid", L->show_grid);
    cJSON_AddStringToObject(s, "material", L->material);
    cJSON_AddNumberToObject(s, "filament_d", L->filament_d);
    cJSON_AddNumberToObject(s, "price_kg", L->price_kg);
    cJSON_AddStringToObject(s, "currency", L->currency);
    cJSON *bins = cJSON_AddArrayToObject(doc, "bins");
    for (int i = 0; i < L->nbins; i++) {
        const bin_t *b = &L->bins[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", b->id);
        cJSON_AddNumberToObject(o, "x", b->x);
        cJSON_AddNumberToObject(o, "y", b->y);
        cJSON_AddNumberToObject(o, "w", b->w);
        cJSON_AddNumberToObject(o, "d", b->d);
        cJSON_AddNumberToObject(o, "scoop", b->scoop);
        if (b->parked) cJSON_AddTrueToObject(o, "parked");
        cJSON_AddItemToArray(bins, o);
    }
    if (L->sel[0]) cJSON_AddStringToObject(doc, "selected", L->sel);
    cJSON_AddNumberToObject(doc, "next", L->next);
    if (L->folder >= 0) cJSON_AddNumberToObject(doc, "folder", L->folder);
    cJSON_AddBoolToObject(doc, "dirty", L->dirty);
    cJSON *args = cJSON_CreateObject();
    cJSON_AddItemToObject(args, "document", doc);
    return run("storage.set", args, NULL, err);
}

static bin_t *find_bin(layout_t *L, const char *id) {
    for (int i = 0; i < L->nbins; i++)
        if (strcmp(L->bins[i].id, id) == 0) return &L->bins[i];
    return NULL;
}

// Fill each bin's status, the used/free counts and the occupancy map (owner index + 1, 0 free).
static void analyse(layout_t *L, short *occ) {
    int gx = L->grid_x, gy = L->grid_y;
    memset(occ, 0, sizeof(short) * gx * gy);
    L->used = 0;
    L->problems = 0;
    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
        strcpy(b->status, "ok");
        if (b->parked) {
            snprintf(b->status, sizeof b->status, "no room (not built)");
            L->problems++;
            continue;
        }
        if (b->x + b->w > gx || b->y + b->d > gy) {
            snprintf(b->status, sizeof b->status, "outside grid");
            L->problems++;
            continue;
        }
        for (int yy = b->y; yy < b->y + b->d; yy++)
            for (int xx = b->x; xx < b->x + b->w; xx++) {
                short *c = &occ[yy * gx + xx];
                if (*c && strcmp(b->status, "ok") == 0) {
                    snprintf(b->status, sizeof b->status, "overlaps %s", L->bins[*c - 1].id);
                    L->problems++;
                }
                if (!*c) { *c = (short)(i + 1); L->used++; }
            }
    }
    L->free_cells = gx * gy - L->used;
}

// ---------------------------------------------------------------------------------------------
// Geometry

static const char *COLORS[] = {"#2f6fb4", "#d9822b", "#3a9a5b", "#c0392b", "#8e44ad", "#d4ac0d",
                               "#16a085", "#e67e22", "#2980b9", "#7f8c8d", "#e84393", "#27ae60"};

typedef struct {
    int ids[4096];
    int n;
} feats_t;

static void note_feature(feats_t *F, cJSON *reply) {
    const cJSON *f = cJSON_GetObjectItemCaseSensitive(reply, "feature");
    if (cJSON_IsNumber(f) && F->n < 4096) F->ids[F->n++] = f->valueint;
}

// Run a feature command; record its feature id. Returns false only for a fatal error; an
// ordinary failure sets *failed and the reason.
static bool feature(const char *command, cJSON *args, feats_t *F, bool *failed, char *why, size_t whylen, perr_t *err) {
    cJSON *reply = NULL;
    *failed = false;
    if (!run(command, args, &reply, err)) {
        if (fatal(err)) return false;
        *failed = true;
        if (why) snprintf(why, whylen, "%s", err_text(err));
        return true;
    }
    note_feature(F, reply);
    cJSON_Delete(reply);
    return true;
}

static bool color(const char *body, const char *hex, perr_t *err) {
    cJSON *a = cJSON_CreateObject();
    cJSON *bodies = cJSON_AddArrayToObject(a, "bodies");
    cJSON_AddItemToArray(bodies, cJSON_CreateString(body));
    cJSON_AddStringToObject(a, "color", hex);
    if (!run("appearance.assign", a, NULL, err) && fatal(err)) return false;
    return true;
}

// Delete the features made last time, if their folder is still there.
static bool clear_old(layout_t *L, perr_t *err) {
    if (L->folder < 0) return true;
    cJSON *a = cJSON_CreateObject();
    cJSON_AddFalseToObject(a, "measure");
    cJSON_AddFalseToObject(a, "bodies");
    cJSON_AddStringToObject(a, "timeline", "summary");
    cJSON *reply = NULL;
    if (!run("document.inspect", a, &reply, err)) return false;
    bool present = false;
    const cJSON *folders = cJSON_GetObjectItemCaseSensitive(reply, "timeline_folders");
    const cJSON *f;
    cJSON_ArrayForEach(f, folders) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(f, "id");
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(f, "name");
        if (cJSON_IsNumber(id) && id->valueint == L->folder && cJSON_IsString(name) && strcmp(name->valuestring, FOLDER_NAME) == 0)
            present = true;
    }
    cJSON_Delete(reply);
    if (present) {
        cJSON *d = cJSON_CreateObject();
        cJSON *g = cJSON_AddArrayToObject(d, "groups");
        cJSON_AddItemToArray(g, cJSON_CreateNumber(L->folder));
        if (!run("timeline.delete", d, NULL, err)) return false;
    }
    L->folder = -1;
    return true;
}

// A length for a command: always with its unit, because SolidCraft reads a bare number in a size
// field in the design's own units (inches in an inch design). Points and picks are always mm.
static void add_len(cJSON *o, const char *key, double mm) {
    char t[48];
    snprintf(t, sizeof t, "%.6f mm", mm);
    cJSON_AddStringToObject(o, key, t);
}

typedef struct {
    double xl, xh, yl, yh, cx, cy, scoop, r, ri; // ri: pocket (inside) corner radius, 0 = sharp
    bool ok;
} geom_t;

#define HOST_CALL_BUDGET 240

// Mark the bins a failed corner fillet covered (which: 1 outside radius, 2 inside radius).
static void corner_failed(layout_t *L, const geom_t *G, int which, double r, const char *why) {
    for (int k = 0; k < L->nbins; k++) {
        double v = which == 1 ? G[k].r : G[k].ri;
        if (!G[k].ok || fabs(v - r) > 1e-9) continue;
        bin_t *b = &L->bins[k];
        if (strcmp(b->status, "ok") == 0 || strncmp(b->status, "scoop limited", 13) == 0) {
            snprintf(b->status, sizeof b->status, "%s corners failed: %.50s", which == 1 ? "outside" : "pocket", why);
            L->problems++;
        }
    }
}

static bool rebuild(layout_t *L, perr_t *err) {
    if (!clear_old(L, err)) return false;
    const int gx = L->grid_x, gy = L->grid_y;
    short *occ = calloc((size_t)gx * gy, sizeof(short));
    analyse(L, occ);
    static feats_t F;
    static geom_t G[MAX_BINS];
    F.n = 0;
    bool failed;
    char why[256];
    const double W = L->drawer_w, D = L->drawer_d, H = L->drawer_h;
    const double ux = W / gx, uy = D / gy, c = L->clearance, wall = L->wall, flr = L->floor_t, h = H - L->top_gap;

    // Geometry of each bin, and the host calls a rebuild will take.
    int calls = 10;
    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
        geom_t *g = &G[i];
        g->ok = false;
        if (b->parked || strcmp(b->status, "outside grid") == 0) continue;
        g->xl = -W / 2 + b->x * ux + c; g->xh = -W / 2 + (b->x + b->w) * ux - c;
        g->yl = -D / 2 + b->y * uy + c; g->yh = -D / 2 + (b->y + b->d) * uy - c;
        g->cx = (g->xl + g->xh) / 2; g->cy = (g->yl + g->yh) / 2;
        double lx = g->xh - g->xl, ly = g->yh - g->yl;
        if (lx < 2 * wall + 1 || ly < 2 * wall + 1 || h < flr + 1) {
            snprintf(b->status, sizeof b->status, "too small for the wall");
            L->problems++;
            continue;
        }
        double pmin = fmin(lx, ly) - 2 * wall; // pocket's short side
        double maxs = fmin(pmin / 2 - 1.0, h - flr - 1.0);
        double want = b->scoop;
        g->scoop = want;
        if (g->scoop > maxs) g->scoop = maxs > 0 ? floor(maxs * 10) / 10 : 0;
        if (g->scoop < 0.05) g->scoop = 0;
        // Outside corners: whatever was asked, up to fully rounded ends.
        g->r = fmin(L->corner_r, fmin(lx, ly) / 2 - 0.1);
        if (g->r < 0.05) g->r = 0;
        // Inside (pocket) corners follow the outside at r - wall, so the wall stays even and a big
        // outside round can't break through into a sharp pocket corner (it does past ~3.4 x wall).
        // A scoop can't chamfer round an inside corner tighter than itself, so with a scoop the
        // pocket corner is either sharp (when the outside round is small enough to allow it) or
        // rounded a little wider than the scoop.
        g->ri = g->r - wall;
        if (g->ri < 0.05) g->ri = 0;
        if (g->scoop > 0 && g->ri > 0 && g->ri < g->scoop + 0.5) g->ri = g->r <= 3 * wall ? 0 : g->scoop + 0.5;
        if (g->ri > pmin / 2 - 0.1) g->ri = pmin / 2 - 0.1;
        if (g->ri > 0 && g->scoop > g->ri - 0.5) g->scoop = floor((g->ri - 0.5) * 10) / 10;
        if (g->scoop < 0.05) g->scoop = 0;
        if (g->scoop < want - 1e-6 && strcmp(b->status, "ok") == 0)
            snprintf(b->status, sizeof b->status, "scoop limited to %.1f mm", g->scoop);
        g->ok = true;
        calls += 2;
    }
    // One feature per distinct scoop, outside radius and inside radius.
    {
        static double seen[3][MAX_BINS];
        int ns[3] = {0, 0, 0};
        for (int i = 0; i < L->nbins; i++) {
            if (!G[i].ok) continue;
            double v[3] = {G[i].scoop, G[i].r, G[i].ri};
            for (int k = 0; k < 3; k++) {
                if (v[k] <= 0) continue;
                bool dup = false;
                for (int j = 0; j < ns[k] && !dup; j++) dup = fabs(seen[k][j] - v[k]) < 1e-9;
                if (!dup) seen[k][ns[k]++] = v[k];
            }
        }
        calls += ns[0] + ns[1] + ns[2];
    }
    calls += 2 + 12; // drawer, colours
    if (L->show_free) calls += gy + 1;
    int label_step = 1;
    while ((gx + label_step - 1) / label_step + (gy + label_step - 1) / label_step > 60) label_step++;
    if (L->show_grid) calls += 4 + (gx + label_step - 1) / label_step + (gy + label_step - 1) / label_step;
    if (calls > HOST_CALL_BUDGET) {
        free(occ);
        set_invalid(err, "bins", "too many bins for one rebuild (SolidCraft allows 256 host calls per run): use fewer bins, or turn off Show free cells");
        return false;
    }

    if (L->show_drawer) {
        const double t = L->drawer_wall;
        cJSON *a = cJSON_CreateObject();
        add_len(a, "length", W + 2 * t);
        add_len(a, "width", D + 2 * t);
        add_len(a, "height", H + t);
        cJSON_AddItemToObject(a, "center", arr3(0, 0, (H - t) / 2));
        cJSON_AddStringToObject(a, "operation", "new");
        cJSON_AddStringToObject(a, "body_name", "Drawer");
        cJSON_AddStringToObject(a, "name", "Drawer");
        if (!feature("solid.box", a, &F, &failed, why, sizeof why, err)) return false;
        if (!failed) {
            a = cJSON_CreateObject();
            cJSON_AddStringToObject(a, "body", "Drawer");
            cJSON *faces = cJSON_AddArrayToObject(a, "faces");
            cJSON_AddItemToArray(faces, arr3(0, 0, H));
            add_len(a, "thickness", t);
            cJSON_AddStringToObject(a, "name", "Drawer shell");
            if (!feature("solid.shell", a, &F, &failed, why, sizeof why, err)) return false;
            if (!color("Drawer", "#8a8f96", err)) return false;
        }
    }


    // Grid lines on the drawer floor, and column / row numbers outside it (0-based, as in the
    // bin dialog). A sketch: it shows in the model but is never printed or exported as a body.
    if (L->show_grid) {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "plane", "XY");
        add_len(a, "offset", 0.05);
        cJSON_AddStringToObject(a, "name", "Organizer grid");
        cJSON *reply = NULL;
        if (!run("sketch.create", a, &reply, err)) {
            if (fatal(err)) return false;
        } else {
            const cJSON *sid = cJSON_GetObjectItemCaseSensitive(reply, "sketch");
            if (cJSON_IsNumber(sid) && F.n < 4096) F.ids[F.n++] = sid->valueint;
            cJSON_Delete(reply);
            // Rows, then columns: each as one zig-zag line whose every segment lies on a grid line.
            for (int pass = 0; pass < 2; pass++) {
                cJSON *l = cJSON_CreateObject();
                cJSON *pts = cJSON_AddArrayToObject(l, "points");
                int n = pass == 0 ? gy : gx;
                for (int k = 0; k <= n; k++) {
                    double t = pass == 0 ? -D / 2 + k * uy : -W / 2 + k * ux;
                    double a0 = pass == 0 ? -W / 2 : -D / 2, a1 = pass == 0 ? W / 2 : D / 2;
                    double first = (k % 2 == 0) ? a0 : a1, second = (k % 2 == 0) ? a1 : a0;
                    cJSON *p1 = cJSON_CreateArray(), *p2 = cJSON_CreateArray();
                    cJSON_AddItemToArray(p1, cJSON_CreateNumber(pass == 0 ? first : t));
                    cJSON_AddItemToArray(p1, cJSON_CreateNumber(pass == 0 ? t : first));
                    cJSON_AddItemToArray(p2, cJSON_CreateNumber(pass == 0 ? second : t));
                    cJSON_AddItemToArray(p2, cJSON_CreateNumber(pass == 0 ? t : second));
                    cJSON_AddItemToArray(pts, p1);
                    cJSON_AddItemToArray(pts, p2);
                }
                cJSON_AddFalseToObject(l, "closed");
                if (!run("sketch.line", l, NULL, err) && fatal(err)) return false;
            }
            double th = clampd(fmin(ux, uy) * 0.3, 4, 15);           // text height
            double off = (L->show_drawer ? L->drawer_wall : 0) + 3;   // clear of the drawer wall
            for (int i = 0; i < gx; i += label_step) {
                char num_[8];
                snprintf(num_, sizeof num_, "%d", i);
                cJSON *t = cJSON_CreateObject();
                cJSON_AddStringToObject(t, "text", num_);
                cJSON *at = cJSON_AddArrayToObject(t, "at");
                cJSON_AddItemToArray(at, cJSON_CreateNumber(-W / 2 + (i + 0.5) * ux));
                cJSON_AddItemToArray(at, cJSON_CreateNumber(-D / 2 - off - th));
                add_len(t, "height", th);
                cJSON_AddStringToObject(t, "align", "center");
                if (!run("sketch.text", t, NULL, err) && fatal(err)) return false;
            }
            for (int j = 0; j < gy; j += label_step) {
                char num_[8];
                snprintf(num_, sizeof num_, "%d", j);
                cJSON *t = cJSON_CreateObject();
                cJSON_AddStringToObject(t, "text", num_);
                cJSON *at = cJSON_AddArrayToObject(t, "at");
                cJSON_AddItemToArray(at, cJSON_CreateNumber(-W / 2 - off));
                cJSON_AddItemToArray(at, cJSON_CreateNumber(-D / 2 + (j + 0.5) * uy - th / 2));
                add_len(t, "height", th);
                cJSON_AddStringToObject(t, "align", "right");
                if (!run("sketch.text", t, NULL, err) && fatal(err)) return false;
            }
            if (!run("sketch.finish", cJSON_CreateObject(), NULL, err) && fatal(err)) return false;
        }
    }

    // Each bin: a block and its pocket.
    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
        geom_t *g = &G[i];
        if (!g->ok) continue;
        char body[32], name[48];
        snprintf(body, sizeof body, "Bin %s", b->id);
        cJSON *a = cJSON_CreateObject();
        add_len(a, "length", g->xh - g->xl);
        add_len(a, "width", g->yh - g->yl);
        add_len(a, "height", h);
        cJSON_AddItemToObject(a, "center", arr3(g->cx, g->cy, h / 2));
        cJSON_AddStringToObject(a, "operation", "new");
        cJSON_AddStringToObject(a, "body_name", body);
        cJSON_AddStringToObject(a, "name", body);
        if (!feature("solid.box", a, &F, &failed, why, sizeof why, err)) return false;
        if (failed) { snprintf(b->status, sizeof b->status, "box failed: %.70s", why); L->problems++; g->ok = false; continue; }
        b->built = true;
        // The pocket: cut down to the floor, leaving `wall` at the sides and `flr` at the bottom.
        a = cJSON_CreateObject();
        add_len(a, "length", g->xh - g->xl - 2 * wall);
        add_len(a, "width", g->yh - g->yl - 2 * wall);
        add_len(a, "height", h - flr + 1);
        cJSON_AddItemToObject(a, "center", arr3(g->cx, g->cy, flr + (h - flr + 1) / 2));
        cJSON_AddStringToObject(a, "operation", "cut");
        cJSON *tg = cJSON_AddArrayToObject(a, "targets");
        cJSON_AddItemToArray(tg, cJSON_CreateString(body));
        snprintf(name, sizeof name, "%s pocket", body);
        cJSON_AddStringToObject(a, "name", name);
        if (!feature("solid.box", a, &F, &failed, why, sizeof why, err)) return false;
        if (failed) { snprintf(b->status, sizeof b->status, "pocket failed: %.70s", why); L->problems++; g->ok = false; continue; }
    }

    static bool done[MAX_BINS];
    // Inside (pocket) corners first, so the outside round never meets a sharp pocket corner.
    memset(done, 0, sizeof done);
    for (int i = 0; i < L->nbins; i++) {
        if (!G[i].ok || G[i].ri <= 0 || done[i]) continue;
        double r = G[i].ri;
        cJSON *a = cJSON_CreateObject();
        cJSON *e = cJSON_AddArrayToObject(a, "edges");
        double zm = (flr + h) / 2;
        for (int k = i; k < L->nbins; k++) {
            geom_t *g = &G[k];
            if (!g->ok || done[k] || fabs(g->ri - r) > 1e-9) continue;
            done[k] = true;
            cJSON_AddItemToArray(e, arr3(g->xl + wall, g->yl + wall, zm));
            cJSON_AddItemToArray(e, arr3(g->xh - wall, g->yl + wall, zm));
            cJSON_AddItemToArray(e, arr3(g->xl + wall, g->yh - wall, zm));
            cJSON_AddItemToArray(e, arr3(g->xh - wall, g->yh - wall, zm));
        }
        add_len(a, "radius", r);
        char name[48];
        snprintf(name, sizeof name, "Pocket corners %.1f mm", r);
        cJSON_AddStringToObject(a, "name", name);
        if (!feature("solid.fillet", a, &F, &failed, why, sizeof why, err)) return false;
        if (failed) corner_failed(L, G, 2, r, why);
    }

    // Outside corners: one fillet per radius (normally just one).
    memset(done, 0, sizeof done);
    for (int i = 0; i < L->nbins; i++) {
        if (!G[i].ok || G[i].r <= 0 || done[i]) continue;
        double r = G[i].r;
        cJSON *a = cJSON_CreateObject();
        cJSON *e = cJSON_AddArrayToObject(a, "edges");
        for (int k = i; k < L->nbins; k++) {
            geom_t *g = &G[k];
            if (!g->ok || done[k] || fabs(g->r - r) > 1e-9) continue;
            done[k] = true;
            cJSON_AddItemToArray(e, arr3(g->xl, g->yl, h / 2));
            cJSON_AddItemToArray(e, arr3(g->xh, g->yl, h / 2));
            cJSON_AddItemToArray(e, arr3(g->xl, g->yh, h / 2));
            cJSON_AddItemToArray(e, arr3(g->xh, g->yh, h / 2));
        }
        add_len(a, "radius", r);
        char name[48];
        snprintf(name, sizeof name, "Bin corners %.1f mm", r);
        cJSON_AddStringToObject(a, "name", name);
        if (!feature("solid.fillet", a, &F, &failed, why, sizeof why, err)) return false;
        if (failed) corner_failed(L, G, 1, r, why);
    }

    // Scoops: one chamfer feature per scoop size, covering every bin with that size.
    memset(done, 0, sizeof done);
    for (int i = 0; i < L->nbins; i++) {
        if (!G[i].ok || G[i].scoop <= 0 || done[i]) continue;
        double sz = G[i].scoop;
        cJSON *a = cJSON_CreateObject();
        cJSON *e = cJSON_AddArrayToObject(a, "edges");
        for (int k = i; k < L->nbins; k++) {
            geom_t *g = &G[k];
            if (!g->ok || done[k] || fabs(g->scoop - sz) > 1e-9) continue;
            done[k] = true;
            cJSON_AddItemToArray(e, arr3(g->cx, g->yl + wall, flr));
            cJSON_AddItemToArray(e, arr3(g->cx, g->yh - wall, flr));
            cJSON_AddItemToArray(e, arr3(g->xl + wall, g->cy, flr));
            cJSON_AddItemToArray(e, arr3(g->xh - wall, g->cy, flr));
        }
        add_len(a, "distance", sz);
        char name[48];
        snprintf(name, sizeof name, "Scoops %.1f mm", sz);
        cJSON_AddStringToObject(a, "name", name);
        if (!feature("solid.chamfer", a, &F, &failed, why, sizeof why, err)) return false;
        if (failed)
            for (int k = 0; k < L->nbins; k++)
                if (G[k].ok && fabs(G[k].scoop - sz) <= 1e-9 && strcmp(L->bins[k].status, "ok") == 0) {
                    snprintf(L->bins[k].status, sizeof L->bins[k].status, "scoop failed");
                    L->problems++;
                }
    }

    // Colours: one call per colour.
    for (int col = 0; col < 12; col++) {
        cJSON *a = cJSON_CreateObject();
        cJSON *bodies = cJSON_AddArrayToObject(a, "bodies");
        int n = 0;
        for (int i = col; i < L->nbins; i += 12) {
            if (!L->bins[i].built) continue;
            char body[32];
            snprintf(body, sizeof body, "Bin %s", L->bins[i].id);
            cJSON_AddItemToArray(bodies, cJSON_CreateString(body));
            n++;
        }
        if (!n) { cJSON_Delete(a); continue; }
        cJSON_AddStringToObject(a, "color", COLORS[col]);
        if (!run("appearance.assign", a, NULL, err) && fatal(err)) return false;
    }

    // Free cells: one thin red tile per run of free cells in each row.
    if (L->show_free && L->free_cells > 0) {
        int tile = 0;
        cJSON *tiles = cJSON_CreateArray();
        for (int yy = 0; yy < gy; yy++) {
            int xx = 0;
            while (xx < gx) {
                if (occ[yy * gx + xx]) { xx++; continue; }
                int x0 = xx;
                while (xx < gx && !occ[yy * gx + xx]) xx++;
                char body[32];
                snprintf(body, sizeof body, "Free %d", ++tile);
                cJSON *a = cJSON_CreateObject();
                add_len(a, "length", (xx - x0) * ux - 2 * c);
                add_len(a, "width", uy - 2 * c);
                add_len(a, "height", 0.8);
                cJSON_AddItemToObject(a, "center", arr3(-W / 2 + (x0 + xx) * ux / 2, -D / 2 + (yy + 0.5) * uy, 0.4));
                cJSON_AddStringToObject(a, "operation", "new");
                cJSON_AddStringToObject(a, "body_name", body);
                cJSON_AddStringToObject(a, "name", body);
                if (!feature("solid.box", a, &F, &failed, why, sizeof why, err)) return false;
                if (!failed) cJSON_AddItemToArray(tiles, cJSON_CreateString(body));
            }
        }
        if (cJSON_GetArraySize(tiles) > 0) {
            cJSON *a = cJSON_CreateObject();
            cJSON_AddItemToObject(a, "bodies", tiles);
            cJSON_AddStringToObject(a, "color", "#e74c3c");
            if (!run("appearance.assign", a, NULL, err) && fatal(err)) return false;
        } else {
            cJSON_Delete(tiles);
        }
    }
    free(occ);

    if (F.n > 0) {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "name", FOLDER_NAME);
        cJSON *fs = cJSON_AddArrayToObject(a, "features");
        for (int i = 0; i < F.n; i++) cJSON_AddItemToArray(fs, cJSON_CreateNumber(F.ids[i]));
        cJSON *reply = NULL;
        if (!run("timeline.group", a, &reply, err)) return false;
        const cJSON *g = cJSON_GetObjectItemCaseSensitive(reply, "group");
        if (cJSON_IsNumber(g)) L->folder = g->valueint;
        cJSON_Delete(reply);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Panel data

typedef struct {
    craft_plugin_ui_datum_t *v;
    size_t n, cap;
} cells_t;

static const char *g_skip;
static void put(cells_t *C, const char *path, craft_plugin_types_value_t val) {
    if (g_skip && strcmp(path, g_skip) == 0) return;
    if (C->n == C->cap) {
        C->cap = C->cap ? C->cap * 2 : 256;
        C->v = realloc(C->v, C->cap * sizeof *C->v);
    }
    C->v[C->n].path = S(path);
    C->v[C->n].value = val;
    C->n++;
}
static craft_plugin_types_value_t vnum(double d) { craft_plugin_types_value_t v = {.tag = CRAFT_PLUGIN_TYPES_VALUE_NUMBER}; v.val.number = d; return v; }
static craft_plugin_types_value_t vint(long long i) { craft_plugin_types_value_t v = {.tag = CRAFT_PLUGIN_TYPES_VALUE_INTEGER}; v.val.integer = i; return v; }
static craft_plugin_types_value_t vflag(bool b) { craft_plugin_types_value_t v = {.tag = CRAFT_PLUGIN_TYPES_VALUE_FLAG}; v.val.flag = b; return v; }
static craft_plugin_types_value_t vtext(const char *s) { craft_plugin_types_value_t v = {.tag = CRAFT_PLUGIN_TYPES_VALUE_TEXT}; v.val.text = S(s); return v; }


// Material density in g/cm^3.
static double density(const char *m) {
    static const char *names[] = {"PLA", "PETG", "ABS", "ASA", "TPU"};
    static const double rho[] = {1.24, 1.27, 1.04, 1.07, 1.21};
    for (int i = 0; i < 5; i++)
        if (strcmp(m, names[i]) == 0) return rho[i];
    return 1.24;
}

// Measure the bins SolidCraft built and turn their volume into grams and metres of filament.
// Printed solid: the walls are a few perimeters thick, so infill hardly matters.
static void estimate(layout_t *L) {
    L->total_g = L->total_m = 0;
    for (int i = 0; i < L->nbins; i++) L->bins[i].grams = 0;
    perr_t e;
    cJSON *reply = NULL;
    if (!run("inspect.measure", cJSON_CreateObject(), &reply, &e)) return;
    double rho = density(L->material), vol_total = 0;
    const cJSON *bodies = cJSON_GetObjectItemCaseSensitive(reply, "bodies");
    const cJSON *b;
    cJSON_ArrayForEach(b, bodies) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(b, "name");
        const cJSON *vol = cJSON_GetObjectItemCaseSensitive(b, "volume_mm3");
        if (!cJSON_IsString(name) || !cJSON_IsNumber(vol) || strncmp(name->valuestring, "Bin ", 4) != 0) continue;
        bin_t *bin = find_bin(L, name->valuestring + 4);
        if (!bin || bin->parked) continue;
        bin->grams = vol->valuedouble / 1000.0 * rho;
        vol_total += vol->valuedouble;
    }
    cJSON_Delete(reply);
    L->total_g = vol_total / 1000.0 * rho;
    double r = L->filament_d / 2;
    L->total_m = vol_total / (3.14159265358979 * r * r) / 1000.0;
}

static bool show(layout_t *L, const char *skip, bool clear, perr_t *err) {
    // Counts and statuses come from a sanitized copy, so half-typed values cannot break them.
    static layout_t A;
    A = *L;
    sanitize(&A);
    short *occ = calloc((size_t)A.grid_x * A.grid_y, sizeof(short));
    bool have_status = A.nbins > 0 && A.bins[0].status[0] != 0;
    char saved[MAX_BINS][96];
    for (int i = 0; i < A.nbins; i++) memcpy(saved[i], A.bins[i].status, 96);
    int problems = A.problems;
    analyse(&A, occ);
    if (have_status) {
        for (int i = 0; i < A.nbins; i++) memcpy(A.bins[i].status, saved[i], 96);
        A.problems = problems;
    }
    free(occ);
    for (int i = 0; i < L->nbins; i++) memcpy(L->bins[i].status, A.bins[i].status, 96);
    L->used = A.used; L->free_cells = A.free_cells; L->problems = A.problems;

    cells_t C = {0};
    char path[64], text[160];
    g_skip = skip;
    estimate(L);
    double cost = L->total_g / 1000.0 * L->price_kg;
    snprintf(text, sizeof text, "%.0f g, %.1f m (%.2f mm %s), %s%.2f at %s%.2f/kg", L->total_g, L->total_m, L->filament_d,
             L->material, L->currency, cost, L->currency, L->price_kg);
    put(&C, "/summary/filament", vtext(text));
    snprintf(text, sizeof text, "%d used, %d free of %d", L->used, L->free_cells, A.grid_x * A.grid_y);
    put(&C, "/summary/cells", vtext(text));
    put(&C, "/summary/bin_h", vnum(fmax(0, A.drawer_h - A.top_gap - A.floor_t))); // inside depth of every bin
    if (L->dirty) snprintf(text, sizeof text, "Edited - press Apply to rebuild");
    else if (L->problems == 0) snprintf(text, sizeof text, L->free_cells == 0 ? "Drawer full, no problems" : "No problems");
    else snprintf(text, sizeof text, "%d bin(s) need attention", L->problems);
    put(&C, "/summary/status", vtext(text));

    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
#define CELL(key, val) (snprintf(path, sizeof path, "/bins/%d/" key, i), put(&C, path, val))
        CELL("id", vtext(b->id));
        CELL("x", vint(b->x));
        CELL("y", vint(b->y));
        CELL("w", vint(b->w));
        CELL("d", vint(b->d));
        CELL("scoop", vnum(b->scoop));
        // Inside (cavity) size: the cell span, less clearance and a wall on each side.
        CELL("size_w", vnum(fmax(0, b->w * A.drawer_w / A.grid_x - 2 * A.clearance - 2 * A.wall)));
        CELL("size_d", vnum(fmax(0, b->d * A.drawer_d / A.grid_y - 2 * A.clearance - 2 * A.wall)));
        CELL("grams", vnum(round(b->grams)));
        {
            char c_[24];
            snprintf(c_, sizeof c_, "%s%.2f", L->currency, b->grams / 1000.0 * L->price_kg);
            CELL("cost", vtext(c_));
        }
        CELL("status", vtext(b->status[0] ? b->status : "ok"));
#undef CELL
    }

    g_skip = NULL;
    str_t panel = S(PANEL);
    if (clear && !craft_plugin_ui_clear_data(&panel, err)) return false;
    craft_plugin_ui_list_datum_t list = {.ptr = C.v, .len = C.n};
    if (!craft_plugin_ui_set_data(&panel, &list, err)) return false;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Events

// The value carried by a panel event: {"number": 3}, {"integer": 3}, {"flag": true}, or bare.
static bool event_number(const cJSON *params, double *out) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(params, "value");
    if (cJSON_IsNumber(v)) { *out = v->valuedouble; return true; }
    if (cJSON_IsObject(v)) {
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(v, "number");
        if (!cJSON_IsNumber(n)) n = cJSON_GetObjectItemCaseSensitive(v, "integer");
        if (cJSON_IsNumber(n)) { *out = n->valuedouble; return true; }
    }
    return false;
}

static bool event_flag(const cJSON *params, bool *out) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(params, "value");
    if (cJSON_IsBool(v)) { *out = cJSON_IsTrue(v); return true; }
    if (cJSON_IsObject(v)) {
        const cJSON *f = cJSON_GetObjectItemCaseSensitive(v, "flag");
        if (cJSON_IsBool(f)) { *out = cJSON_IsTrue(f); return true; }
    }
    return false;
}

// The last path segment: "/settings/drawer_w" -> "drawer_w".
static const char *event_key(const cJSON *params) {
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(params, "path");
    if (!cJSON_IsString(p)) return "";
    const char *s = strrchr(p->valuestring, '/');
    return s ? s + 1 : p->valuestring;
}

static const char *event_row(const cJSON *params) {
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(params, "row");
    return cJSON_IsString(r) ? r->valuestring : NULL;
}

static bool apply_setting(layout_t *L, const cJSON *params, perr_t *err) {
    const char *k = event_key(params);
    double v;
    bool f;
    if (strcmp(k, "show_drawer") == 0 || strcmp(k, "show_free") == 0) {
        if (!event_flag(params, &f)) { set_invalid(err, k, "expected on/off"); return false; }
        if (k[5] == 'd') L->show_drawer = f; else L->show_free = f;
        return true;
    }
    if (!event_number(params, &v)) { set_invalid(err, k, "expected a number"); return false; }
    if (strcmp(k, "drawer_w") == 0) L->drawer_w = v;
    else if (strcmp(k, "drawer_d") == 0) L->drawer_d = v;
    else if (strcmp(k, "drawer_h") == 0) L->drawer_h = v;
    else if (strcmp(k, "grid_x") == 0) L->grid_x = (int)lround(v);
    else if (strcmp(k, "grid_y") == 0) L->grid_y = (int)lround(v);
    else if (strcmp(k, "clearance") == 0) L->clearance = v;
    else if (strcmp(k, "top_gap") == 0) L->top_gap = v;
    else if (strcmp(k, "wall") == 0) L->wall = v;
    else if (strcmp(k, "corner_r") == 0) L->corner_r = v;
    else { set_invalid(err, k, "unknown setting"); return false; }
    return true;
}

static bool apply_bin(layout_t *L, const cJSON *params, perr_t *err) {
    bin_t *b = L->sel[0] ? find_bin(L, L->sel) : NULL;
    if (!b) { set_invalid(err, "bin", "select a bin in the table first"); return false; }
    const char *k = event_key(params);
    double v;
    if (!event_number(params, &v)) { set_invalid(err, k, "expected a number"); return false; }
    if (strcmp(k, "x") == 0) b->x = (int)lround(v);
    else if (strcmp(k, "y") == 0) b->y = (int)lround(v);
    else if (strcmp(k, "w") == 0) b->w = (int)lround(v);
    else if (strcmp(k, "d") == 0) b->d = (int)lround(v);
    else if (strcmp(k, "scoop") == 0) b->scoop = v;
    else { set_invalid(err, k, "unknown bin field"); return false; }
    return true;
}

// Add a bin of w x d at the first place it fits (scanning from the front-left), else at 0,0.
static void add_bin(layout_t *L, int w, int d) {
    if (L->nbins >= MAX_BINS) return;
    short *occ = calloc((size_t)L->grid_x * L->grid_y, sizeof(short));
    analyse(L, occ);
    int px = 0, py = 0;
    bool found = false;
    for (int s = 0; s < 3 && !found; s++) {
        int tw = s == 0 ? w : 1, td = s == 0 ? d : 1;
        for (int yy = 0; yy + td <= L->grid_y && !found; yy++)
            for (int xx = 0; xx + tw <= L->grid_x && !found; xx++) {
                bool fits = true;
                for (int j = yy; j < yy + td && fits; j++)
                    for (int i = xx; i < xx + tw && fits; i++)
                        if (occ[j * L->grid_x + i]) fits = false;
                if (fits) { px = xx; py = yy; w = tw; d = td; found = true; }
            }
    }
    free(occ);
    bin_t *b = &L->bins[L->nbins++];
    memset(b, 0, sizeof *b);
    snprintf(b->id, sizeof b->id, "B%d", L->next++);
    b->x = px; b->y = py; b->w = w; b->d = d; b->scoop = 0;
    b->parked = !found;
    strcpy(L->sel, b->id);
}


// ---------------------------------------------------------------------------------------------
// Arranging

static bool fits(const layout_t *L, const unsigned char *occ, int x, int y, int w, int d) {
    if (x < 0 || y < 0 || x + w > L->grid_x || y + d > L->grid_y) return false;
    for (int j = y; j < y + d; j++)
        for (int i = x; i < x + w; i++)
            if (occ[j * L->grid_x + i]) return false;
    return true;
}

static void mark(const layout_t *L, unsigned char *occ, const bin_t *b) {
    for (int j = b->y; j < b->y + b->d; j++)
        for (int i = b->x; i < b->x + b->w; i++) occ[j * L->grid_x + i] = 1;
}

// The free place nearest (x0, y0) for a w x d bin, trying it turned too. Returns false if none.
static bool nearest(const layout_t *L, const unsigned char *occ, int x0, int y0, int w, int d, int *bx, int *by, bool *turned) {
    double best = 1e18;
    bool found = false;
    for (int t = 0; t < 2; t++) {
        int tw = t ? d : w, td = t ? w : d;
        if (t && w == d) break;
        for (int y = 0; y + td <= L->grid_y; y++)
            for (int x = 0; x + tw <= L->grid_x; x++) {
                double cost = abs(x - x0) + abs(y - y0) + (t ? 0.5 + L->grid_x + L->grid_y : 0); // turn only if no straight fit
                if (cost >= best || !fits(L, occ, x, y, tw, td)) continue;
                best = cost; *bx = x; *by = y; *turned = t; found = true;
            }
    }
    return found;
}

// Keep bin `fixed` (or none, -1) where it is; keep every other bin that still fits; move the rest
// to the nearest free place (largest first), turning one only when it fits no other way; park
// those with no room anywhere. Parked bins are tried again each time.
static void reflow(layout_t *L, int fixed) {
    unsigned char *occ = calloc((size_t)L->grid_x * L->grid_y, 1);
    int order[MAX_BINS], n = 0;
    if (fixed >= 0) {
        bin_t *f = &L->bins[fixed];
        if (f->x + f->w > L->grid_x) f->x = L->grid_x - f->w < 0 ? 0 : L->grid_x - f->w;
        if (f->y + f->d > L->grid_y) f->y = L->grid_y - f->d < 0 ? 0 : L->grid_y - f->d;
        if (fits(L, occ, f->x, f->y, f->w, f->d)) { f->parked = false; mark(L, occ, f); }
        else f->parked = true;
    }
    for (int i = 0; i < L->nbins; i++) {
        bin_t *b = &L->bins[i];
        if (i == fixed) continue;
        if (!b->parked && fits(L, occ, b->x, b->y, b->w, b->d)) mark(L, occ, b);
        else order[n++] = i;
    }
    // Largest displaced bin first: big ones are hardest to place.
    for (int a = 1; a < n; a++)
        for (int k = a; k > 0 && L->bins[order[k]].w * L->bins[order[k]].d > L->bins[order[k - 1]].w * L->bins[order[k - 1]].d; k--) {
            int t = order[k]; order[k] = order[k - 1]; order[k - 1] = t;
        }
    for (int a = 0; a < n; a++) {
        bin_t *b = &L->bins[order[a]];
        int x, y;
        bool turned;
        if (nearest(L, occ, b->x, b->y, b->w, b->d, &x, &y, &turned)) {
            if (turned) { int t = b->w; b->w = b->d; b->d = t; }
            b->x = x; b->y = y; b->parked = false;
            mark(L, occ, b);
        } else {
            b->parked = true;
        }
    }
    free(occ);
}

// One packing attempt: place bins in `order` at the first free place scanning from the
// front-left (row by row), straight if possible, else turned. Returns a score: area placed first,
// then fewer turns, then lower rows.
static double pack_try(const layout_t *L, const int *order, int n, int *px, int *py, bool *pt, bool *pk) {
    unsigned char *occ = calloc((size_t)L->grid_x * L->grid_y, 1);
    double area = 0, turns = 0, rows = 0;
    for (int a = 0; a < n; a++) {
        const bin_t *b = &L->bins[order[a]];
        bool placed = false;
        for (int t = 0; t < 2 && !placed; t++) {
            int w = t ? b->d : b->w, d = t ? b->w : b->d;
            if (t && b->w == b->d) break;
            for (int y = 0; y + d <= L->grid_y && !placed; y++)
                for (int x = 0; x + w <= L->grid_x && !placed; x++)
                    if (fits(L, occ, x, y, w, d)) {
                        for (int j = y; j < y + d; j++)
                            for (int i = x; i < x + w; i++) occ[j * L->grid_x + i] = 1;
                        px[order[a]] = x; py[order[a]] = y; pt[order[a]] = t; pk[order[a]] = false;
                        area += b->w * b->d; turns += t; rows += y;
                        placed = true;
                    }
        }
        if (!placed) pk[order[a]] = true;
    }
    free(occ);
    return area * 1e6 - turns * 1e3 - rows;
}

// Pack every bin again from the front-left corner. Tries a few sensible orders and some shuffled
// ones, and keeps the best (most area placed, fewest bins turned).
static void pack_all(layout_t *L) {
    int n = L->nbins;
    if (n == 0) return;
    static int order[MAX_BINS], bx[MAX_BINS], by[MAX_BINS], tx[MAX_BINS], ty[MAX_BINS];
    static bool bt[MAX_BINS], bp[MAX_BINS], tt[MAX_BINS], tp[MAX_BINS];
    double best = -1e300;
    unsigned seed = 12345;
    for (int attempt = 0; attempt < 400; attempt++) {
        for (int i = 0; i < n; i++) order[i] = i;
        int mode = attempt < 5 ? attempt : 5;
        // 0 current order, 1 area, 2 depth, 3 width, 4 longest side; 5 shuffled
        for (int a = 1; a < n && mode >= 1 && mode <= 4; a++)
            for (int k = a; k > 0; k--) {
                const bin_t *p = &L->bins[order[k]], *q = &L->bins[order[k - 1]];
                int kp = mode == 1 ? p->w * p->d : mode == 2 ? p->d : mode == 3 ? p->w : (p->w > p->d ? p->w : p->d);
                int kq = mode == 1 ? q->w * q->d : mode == 2 ? q->d : mode == 3 ? q->w : (q->w > q->d ? q->w : q->d);
                if (kp <= kq) break;
                int t = order[k]; order[k] = order[k - 1]; order[k - 1] = t;
            }
        if (mode == 5)
            for (int i = n - 1; i > 0; i--) {
                seed = seed * 1103515245u + 12345u;
                int j = (int)((seed >> 8) % (unsigned)(i + 1));
                int t = order[i]; order[i] = order[j]; order[j] = t;
            }
        double score = pack_try(L, order, n, tx, ty, tt, tp);
        if (score > best) {
            best = score;
            memcpy(bx, tx, sizeof(int) * n); memcpy(by, ty, sizeof(int) * n);
            memcpy(bt, tt, sizeof(bool) * n); memcpy(bp, tp, sizeof(bool) * n);
        }
    }
    for (int i = 0; i < n; i++) {
        bin_t *b = &L->bins[i];
        b->parked = bp[i];
        if (bp[i]) continue;
        if (bt[i]) { int t = b->w; b->w = b->d; b->d = t; }
        b->x = bx[i]; b->y = by[i];
    }
}

static void remove_bin(layout_t *L, const char *id) {
    for (int i = 0; i < L->nbins; i++)
        if (strcmp(L->bins[i].id, id) == 0) {
            memmove(&L->bins[i], &L->bins[i + 1], (size_t)(L->nbins - i - 1) * sizeof(bin_t));
            L->nbins--;
            break;
        }
    if (strcmp(L->sel, id) == 0) {
        if (L->nbins) strcpy(L->sel, L->bins[0].id);
        else L->sel[0] = 0;
    }
}

static void clear_status(layout_t *L) {
    for (int i = 0; i < L->nbins; i++) { L->bins[i].status[0] = 0; L->bins[i].built = false; }
}


// True while a dialog's live preview runs the entry on a scratch design.
static bool in_preview(void) {
    perr_t e;
    cJSON *reply = NULL;
    if (!run("plugin.preview", cJSON_CreateObject(), &reply, &e)) return false;
    bool p = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "preview"));
    cJSON_Delete(reply);
    return p;
}

// Ask the host to open one of this plugin's entry dialogs, filled with `params` (consumed).
static bool open_form(const char *entry, cJSON *params, perr_t *err) {
    char *t = cJSON_PrintUnformatted(params);
    cJSON_Delete(params);
    str_t e = S(entry), p = S(t);
    free(t);
    return craft_plugin_forms_open(&e, &p, err);
}

// Length units the dialogs offer, with mm per unit.
static const char *UNIT_NAMES[] = {"mm", "cm", "m", "in", "ft"};
static const double UNIT_MM[] = {1.0, 10.0, 1000.0, 25.4, 304.8};

static double unit_mm(const char *u) {
    for (int i = 0; i < 5; i++)
        if (u && strcmp(u, UNIT_NAMES[i]) == 0) return UNIT_MM[i];
    return 1.0;
}

// The open design's length unit, as one of UNIT_NAMES (mm when it can't be read).
static const char *design_units(void) {
    static char u[8];
    strcpy(u, "mm");
    perr_t e;
    cJSON *a = cJSON_CreateObject();
    cJSON_AddFalseToObject(a, "measure");
    cJSON_AddFalseToObject(a, "bodies");
    cJSON_AddFalseToObject(a, "timeline");
    cJSON *reply = NULL;
    if (run("document.inspect", a, &reply, &e)) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(reply, "units");
        if (cJSON_IsString(v))
            for (int i = 0; i < 5; i++)
                if (strcmp(v->valuestring, UNIT_NAMES[i]) == 0) strcpy(u, UNIT_NAMES[i]);
        cJSON_Delete(reply);
    }
    return u;
}

// A length in mm shown in `per` mm units, rounded so the dialog shows tidy numbers.
static double shown(double mm, double per) {
    double v = mm / per;
    return round(v * 10000.0) / 10000.0;
}

static double param_len(const cJSON *p, const char *key, double dflt_mm, double per) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(p, key);
    return cJSON_IsNumber(v) ? v->valuedouble * per : dflt_mm;
}

static double param_units(const cJSON *p) {
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(p, "units");
    return unit_mm(cJSON_IsString(u) ? u->valuestring : "mm");
}

static cJSON *settings_json(const layout_t *L) {
    const char *u = design_units();
    double per = unit_mm(u);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "units", u);
    cJSON_AddNumberToObject(o, "grid_x", L->grid_x);
    cJSON_AddNumberToObject(o, "grid_y", L->grid_y);
    cJSON_AddNumberToObject(o, "drawer_w", shown(L->drawer_w, per));
    cJSON_AddNumberToObject(o, "drawer_d", shown(L->drawer_d, per));
    cJSON_AddNumberToObject(o, "drawer_h", shown(L->drawer_h, per));
    cJSON_AddNumberToObject(o, "clearance", shown(L->clearance, per));
    cJSON_AddNumberToObject(o, "top_gap", shown(L->top_gap, per));
    cJSON_AddNumberToObject(o, "wall", shown(L->wall, per));
    cJSON_AddNumberToObject(o, "floor", shown(L->floor_t, per));
    cJSON_AddNumberToObject(o, "corner_r", shown(L->corner_r, per));
    cJSON_AddBoolToObject(o, "show_drawer", L->show_drawer);
    cJSON_AddBoolToObject(o, "show_free", L->show_free);
    cJSON_AddBoolToObject(o, "auto_arrange", L->auto_arrange);
    cJSON_AddBoolToObject(o, "show_grid", L->show_grid);
    cJSON_AddStringToObject(o, "material", L->material);
    cJSON_AddNumberToObject(o, "filament_d", L->filament_d);
    cJSON_AddNumberToObject(o, "price_kg", L->price_kg);
    cJSON_AddStringToObject(o, "currency", L->currency);
    return o;
}

static void read_settings(layout_t *L, const cJSON *p) {
    double per = param_units(p);
    L->grid_x = (int)lround(num(p, "grid_x", L->grid_x));
    L->grid_y = (int)lround(num(p, "grid_y", L->grid_y));
    L->drawer_w = param_len(p, "drawer_w", L->drawer_w, per);
    L->drawer_d = param_len(p, "drawer_d", L->drawer_d, per);
    L->drawer_h = param_len(p, "drawer_h", L->drawer_h, per);
    L->clearance = param_len(p, "clearance", L->clearance, per);
    L->top_gap = param_len(p, "top_gap", L->top_gap, per);
    L->wall = param_len(p, "wall", L->wall, per);
    L->floor_t = param_len(p, "floor", L->floor_t, per);
    L->corner_r = param_len(p, "corner_r", L->corner_r, per);
    L->show_drawer = flag(p, "show_drawer", L->show_drawer);
    L->show_free = flag(p, "show_free", L->show_free);
    L->auto_arrange = flag(p, "auto_arrange", L->auto_arrange);
    L->show_grid = flag(p, "show_grid", L->show_grid);
    const cJSON *mat = cJSON_GetObjectItemCaseSensitive(p, "material");
    if (cJSON_IsString(mat)) snprintf(L->material, sizeof L->material, "%s", mat->valuestring);
    L->filament_d = num(p, "filament_d", L->filament_d);
    L->price_kg = num(p, "price_kg", L->price_kg);
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(p, "currency");
    if (cJSON_IsString(cur) && cur->valuestring[0]) snprintf(L->currency, sizeof L->currency, "%s", cur->valuestring);
}

static cJSON *bin_json(const bin_t *b) {
    const char *u = design_units();
    double per = unit_mm(u);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", b->id);
    cJSON_AddStringToObject(o, "units", u);
    cJSON_AddNumberToObject(o, "w", b->w);
    cJSON_AddNumberToObject(o, "d", b->d);
    cJSON_AddNumberToObject(o, "x", b->x);
    cJSON_AddNumberToObject(o, "y", b->y);
    cJSON_AddNumberToObject(o, "scoop", shown(b->scoop, per));
    return o;
}

bool exports_craft_plugin_entry_execute(str_t *entry_s, exports_craft_plugin_entry_json_t *params_s,
                                         exports_craft_plugin_entry_json_t *ret, perr_t *err) {
    static layout_t L;
    char *entry = cstr(entry_s), *ptext = cstr(params_s);
    cJSON *params = cJSON_Parse(ptext);
    if (!params) params = cJSON_CreateObject();
    bool ok = true;

    load(&L, err, &ok);
    if (!ok) goto done;
    clear_status(&L);

    bool rebuild_now = false, store = true;
    bool preview = in_preview();

    if (strcmp(entry, "open") == 0 || strcmp(entry, "rebuild") == 0) {
        rebuild_now = true;
    } else if (strcmp(entry, "settings") == 0) {
        // Open the drawer dialog filled with the current values; it runs `setup` on OK.
        if (!open_form("setup", settings_json(&L), err)) { ok = false; goto done; }
        store = false;
    } else if (strcmp(entry, "setup") == 0) {
        read_settings(&L, params);
        sanitize(&L);
        if (L.auto_arrange) reflow(&L, -1);
        rebuild_now = true;
    } else if (strcmp(entry, "edit-bin") == 0) {
        const char *row = event_row(params);
        const char *which = row ? row : L.sel;
        bin_t *b = which && which[0] ? find_bin(&L, which) : NULL;
        if (!b) { set_invalid(err, "row", "select a bin in the table first"); ok = false; goto done; }
        if (!open_form("bin", bin_json(b), err)) { ok = false; goto done; }
        store = false;
    } else if (strcmp(entry, "bin") == 0) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(params, "id");
        bin_t *b = cJSON_IsString(id) ? find_bin(&L, id->valuestring) : NULL;
        if (!b) {
            // A new bin from the dialog with no id.
            if (L.nbins >= MAX_BINS) { set_invalid(err, "bins", "too many bins"); ok = false; goto done; }
            b = &L.bins[L.nbins++];
            memset(b, 0, sizeof *b);
            snprintf(b->id, sizeof b->id, "B%d", L.next++);
        }
        b->w = (int)lround(num(params, "w", b->w));
        b->d = (int)lround(num(params, "d", b->d));
        b->x = (int)lround(num(params, "x", b->x));
        b->y = (int)lround(num(params, "y", b->y));
        b->scoop = param_len(params, "scoop", b->scoop, param_units(params));
        snprintf(L.sel, sizeof L.sel, "%s", b->id);
        b->parked = false;
        sanitize(&L);
        if (L.auto_arrange) reflow(&L, (int)(b - L.bins));
        rebuild_now = true;
    } else if (strcmp(entry, "add") == 0) {
        sanitize(&L);
        add_bin(&L, 1, 1);
        rebuild_now = true;
    } else if (strcmp(entry, "remove") == 0) {
        const char *row = event_row(params);
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(params, "id");
        const char *which = row ? row : (cJSON_IsString(id) ? id->valuestring : NULL);
        if (!which || !which[0] || !find_bin(&L, which)) { set_invalid(err, "row", "select a bin in the table first"); ok = false; goto done; }
        remove_bin(&L, which);
        rebuild_now = true;
    } else if (strcmp(entry, "pack") == 0) {
        sanitize(&L);
        pack_all(&L);
        rebuild_now = true;
    } else if (strcmp(entry, "clear") == 0) {
        L.nbins = 0;
        L.sel[0] = 0;
        rebuild_now = true;
    } else if (strcmp(entry, "refresh") == 0) {
        store = false;
    } else {
        set_invalid(err, "entry", "unknown entry");
        ok = false;
        goto done;
    }

    if (rebuild_now) {
        sanitize(&L);
        if (!rebuild(&L, err)) { ok = false; goto done; }
        L.dirty = false;
    }
    if (store && !save(&L, err)) { ok = false; goto done; }
    if (!preview) {
        if (!show(&L, NULL, true, err)) { ok = false; goto done; }
        if (strcmp(entry, "open") == 0) {
            str_t panel = S(PANEL);
            if (!craft_plugin_ui_show_panel(&panel, true, err)) { ok = false; goto done; }
        }
        // A new bin: open its dialog so it can be sized and placed right away.
        if (strcmp(entry, "add") == 0) {
            bin_t *b = find_bin(&L, L.sel);
            if (b && !open_form("bin", bin_json(b), err)) { ok = false; goto done; }
        }
    }

    {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddNumberToObject(r, "bins", L.nbins);
        cJSON_AddNumberToObject(r, "cells_used", L.used);
        cJSON_AddNumberToObject(r, "cells_free", L.free_cells);
        cJSON_AddNumberToObject(r, "problems", L.problems);
        cJSON *st = cJSON_AddArrayToObject(r, "bin_status");
        for (int i = 0; i < L.nbins; i++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", L.bins[i].id);
            cJSON_AddStringToObject(o, "status", L.bins[i].status[0] ? L.bins[i].status : "ok");
            cJSON_AddItemToArray(st, o);
        }
        char *t = cJSON_PrintUnformatted(r);
        cJSON_Delete(r);
        *ret = S(t);
        free(t);
    }

done:
    cJSON_Delete(params);
    free(entry);
    free(ptext);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Panel declaration (must match runtime.ui in plugin.json)

static craft_plugin_ui_field_t fld(const char *key, const char *label, craft_plugin_ui_field_kind_t kind, const char *on_change) {
    craft_plugin_ui_field_t f = {0};
    f.key = S(key);
    f.label = S(label);
    f.kind = kind;
    f.choices.ptr = NULL;
    f.choices.len = 0;
    f.on_change = on_change ? SOME(on_change) : NONE();
    return f;
}

static craft_plugin_ui_column_t col(const char *key, const char *label, const char *unit) {
    craft_plugin_ui_column_t c = {.key = S(key), .label = S(label)};
    c.unit = unit ? SOME(unit) : NONE();
    return c;
}

static craft_plugin_ui_button_spec_t btn(const char *label, const char *entry) {
    craft_plugin_ui_button_spec_t b = {.label = S(label), .icon = NONE(), .entry = S(entry)};
    return b;
}

void exports_craft_plugin_ui_provider_describe(craft_plugin_ui_declarations_t *ret) {
    enum { N = 4 };
    craft_plugin_ui_node_t *nodes = calloc(N, sizeof *nodes);
    const craft_plugin_ui_field_kind_t NUM = CRAFT_PLUGIN_UI_FIELD_KIND_NUMBER, TXT = CRAFT_PLUGIN_UI_FIELD_KIND_TEXT;

    // 0: toolbar, summary, table
    nodes[0].widget.tag = CRAFT_PLUGIN_UI_WIDGET_GROUP;
    {
        uint32_t *k = malloc(3 * sizeof(uint32_t));
        k[0] = 1; k[1] = 2; k[2] = 3;
        nodes[0].widget.val.group.ptr = k;
        nodes[0].widget.val.group.len = 3;
    }

    nodes[1].widget.tag = CRAFT_PLUGIN_UI_WIDGET_TOOLBAR;
    {
        craft_plugin_ui_button_spec_t *b = malloc(7 * sizeof *b);
        b[0] = btn("Drawer settings", "settings");
        b[1] = btn("Add bin", "add");
        b[2] = btn("Edit bin", "edit-bin");
        b[3] = btn("Remove bin", "remove");
        b[4] = btn("Auto-arrange", "pack");
        b[5] = btn("Clear all", "clear");
        b[6] = btn("Refresh", "refresh");
        nodes[1].widget.val.toolbar.ptr = b;
        nodes[1].widget.val.toolbar.len = 7;
    }

    nodes[2].widget.tag = CRAFT_PLUGIN_UI_WIDGET_FORM;
    nodes[2].widget.val.form.bind = S("/summary");
    {
        craft_plugin_ui_field_t *f = malloc(4 * sizeof *f);
        f[0] = fld("status", "Status", TXT, NULL);
        f[1] = fld("filament", "Filament, all bins", TXT, NULL);
        f[2] = fld("cells", "Cells", TXT, NULL);
        f[3] = fld("bin_h", "Inside height", CRAFT_PLUGIN_UI_FIELD_KIND_LENGTH, NULL);
        nodes[2].widget.val.form.fields.ptr = f;
        nodes[2].widget.val.form.fields.len = 4;
    }

    nodes[3].widget.tag = CRAFT_PLUGIN_UI_WIDGET_TABLE;
    {
        craft_plugin_ui_table_spec_t *t = &nodes[3].widget.val.table;
        t->bind = S("/bins");
        t->row_id = S("id");
        craft_plugin_ui_column_t *c = malloc(11 * sizeof *c);
        c[0] = col("id", "Bin", NULL);
        c[1] = col("w", "W", NULL);
        c[2] = col("d", "D", NULL);
        c[3] = col("x", "Col", NULL);
        c[4] = col("y", "Row", NULL);
        c[5] = col("size_w", "In W", "length");
        c[6] = col("size_d", "In D", "length");
        c[7] = col("scoop", "Scoop", "length");
        c[8] = col("grams", "g", NULL);
        c[9] = col("cost", "Cost", NULL);
        c[10] = col("status", "Status", NULL);
        t->columns.ptr = c;
        t->columns.len = 11;
        t->select = CRAFT_PLUGIN_UI_SELECTION_MODE_SINGLE;
        t->on_select = NONE();
        t->on_edit = SOME("edit-bin");
    }

    craft_plugin_ui_panel_spec_t *panel = calloc(1, sizeof *panel);
    panel->id = S(PANEL);
    panel->title = S("Drawer Organizer");
    craft_plugin_ui_dock_zone_t *z = malloc(2);
    z[0] = CRAFT_PLUGIN_UI_DOCK_ZONE_RIGHT;
    z[1] = CRAFT_PLUGIN_UI_DOCK_ZONE_LEFT;
    panel->zones.ptr = z;
    panel->zones.len = 2;
    panel->layout.root = 0;
    panel->layout.nodes.ptr = nodes;
    panel->layout.nodes.len = N;

    ret->ui_version = 1;
    ret->panels.ptr = panel;
    ret->panels.len = 1;
    ret->workspaces.ptr = NULL;
    ret->workspaces.len = 0;
}

bool exports_craft_plugin_ui_provider_on_event(craft_plugin_ui_ui_event_t *event, perr_t *err) {
    (void)event; (void)err;
    return true;
}
bool exports_craft_plugin_ui_provider_on_enter(str_t *workspace, perr_t *err) {
    (void)workspace; (void)err;
    return true;
}
bool exports_craft_plugin_ui_provider_on_exit(str_t *workspace, perr_t *err) {
    (void)workspace; (void)err;
    return true;
}
