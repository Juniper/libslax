/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * Module loading: find, parse and check the named files and every
 * module they import or include, record each in the db, build the
 * per-file prefix maps, and decide which modules are implemented.
 */

#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <libgen.h>

#include "slaxconfig.h"
#include "yc_int.h"

#ifndef YANGC_MODDIR
#define YANGC_MODDIR "/usr/local/share/yangc/modules"
#endif

#define YC_DATE_LEN 10		/* "YYYY-MM-DD" */

typedef struct yc_strlist_s {
    char **ysl_items;
    unsigned ysl_count;
    unsigned ysl_max;
} yc_strlist_t;

/* One import or include */
typedef struct yc_modref_s {
    yc_modinfo_t *ymr_mod;	/* The module found */
    yc_stmt_id_t ymr_stmt;	/* The import or include statement */
    int ymr_import;		/* Import, not include */
} yc_modref_t;

/* One entry of a file's prefix map */
typedef struct yc_prefix_s {
    char *yp_prefix;
    yc_modinfo_t *yp_mod;	/* Target; NULL for the file's own prefix */
    yc_stmt_id_t yp_stmt;
} yc_prefix_t;

struct yc_modinfo_s {
    yc_module_id_t ymi_id;	/* The db record */
    char *ymi_path;
    char *ymi_name;
    char *ymi_revision;		/* Newest revision, or NULL */
    char *ymi_namespace;	/* Modules only */
    char *ymi_prefix;		/* Own prefix (belongs-to prefix) */
    char *ymi_belongs_name;	/* Submodules: the module named */
    yc_modinfo_t *ymi_belongs;	/* Submodules: the module loaded */
    yc_stmt_id_t ymi_root;
    int ymi_version;
    yc_module_flags_t ymi_flags;
    yc_diag_t ymi_diag;
    yc_modref_t *ymi_refs;	/* Imports and includes, in order */
    unsigned ymi_ref_count;
    unsigned ymi_ref_max;
    yc_prefix_t *ymi_prefixes;
    unsigned ymi_prefix_count;
    unsigned ymi_prefix_max;
    int ymi_color;		/* Cycle search: 0 new, 1 on path, 2 done */
    int ymi_deps_done;
};

struct yc_modset_s {
    yc_db_t *yms_db;
    unsigned yms_gflags;
    yc_strlist_t yms_pdirs;	/* "-p" directories */
    yc_strlist_t yms_fdirs;	/* Directories of the named files */
    yc_strlist_t yms_implement;	/* "-i" requests */
    yc_modinfo_t **yms_mods;	/* All modules, in load order */
    unsigned yms_count;
    unsigned yms_max;
    unsigned yms_next;		/* First module whose deps are not read */
    yc_modinfo_t **yms_stack;	/* Cycle search path */
    unsigned yms_depth;
    yc_diag_t yms_diag;		/* Problems not tied to one file */
};

static int
yc_array_grow (void **arrp, unsigned *maxp, unsigned count, size_t size)
{
    if (count < *maxp)
        return 0;

    unsigned max = *maxp ? *maxp * 2 : 8;
    void *newp = realloc(*arrp, max * size);
    if (newp == NULL)
        return -1;

    *arrp = newp;
    *maxp = max;
    return 0;
}

static void
yc_strlist_add (yc_strlist_t *slp, const char *str)
{
    if (yc_array_grow((void **) &slp->ysl_items, &slp->ysl_max,
                      slp->ysl_count, sizeof(*slp->ysl_items)) < 0)
        return;

    char *cp = strdup(str);
    if (cp)
        slp->ysl_items[slp->ysl_count++] = cp;
}

static void
yc_strlist_clean (yc_strlist_t *slp)
{
    unsigned i;

    for (i = 0; i < slp->ysl_count; i++)
        free(slp->ysl_items[i]);
    free(slp->ysl_items);
    memset(slp, 0, sizeof(*slp));
}

/* Return a "name" or "name@revision" string for messages */
static const char *
yc_modinfo_label (yc_modinfo_t *mip, char *buf, size_t len)
{
    if (mip->ymi_revision)
        snprintf(buf, len, "%s@%s", mip->ymi_name, mip->ymi_revision);
    else
        snprintf(buf, len, "%s", mip->ymi_name);
    return buf;
}

yc_stmt_id_t
yc_modinfo_root (yc_modinfo_t *mip)
{
    return mip->ymi_root;
}

unsigned
yc_modinfo_errors (yc_modinfo_t *mip)
{
    return mip->ymi_diag.ydg_errors;
}

/*
 * Statement helpers.  Substatements are classified by the grammar
 * check, which has to be clean before any of this is used.
 */
static yc_stmt_id_t
yc_load_child (yc_db_t *dbp, yc_stmt_id_t id, yc_kw_t kw)
{
    yc_stmt_id_t cid = yc_stmt_addr(dbp, id)->ys_child;

    for (; !yc_stmt_id_is_null(cid); cid = yc_stmt_addr(dbp, cid)->ys_next)
        if (yc_stmt_addr(dbp, cid)->ys_kw == kw)
            return cid;

    return yc_stmt_id_null_atom();
}

static const char *
yc_load_child_arg (yc_db_t *dbp, yc_stmt_id_t id, yc_kw_t kw)
{
    yc_stmt_id_t cid = yc_load_child(dbp, id, kw);

    if (yc_stmt_id_is_null(cid))
        return NULL;
    return yc_stmt_arg(dbp, yc_stmt_addr(dbp, cid));
}

/* Report a problem at a statement */
static void
yc_load_diag (yc_modinfo_t *mip, yc_diag_level_t level, yc_db_t *dbp,
              yc_stmt_id_t id, const char *fmt, ...)
{
    va_list vap;
    char *msg = NULL;
    unsigned line = 0, col = 0;

    if (!yc_stmt_id_is_null(id)) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        line = ysp->ys_loc.nsl_line;
        col = ysp->ys_loc.nsl_col;
    }

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_diag_add(&mip->ymi_diag, level, line, col, "%s", msg);
    free(msg);
}

/*
 * The search path.  Directories are tried in order: "-p", then
 * $YANG_MODPATH, then the directories of the named files, then the
 * installed modules.  Each is searched for "name.yang",
 * "name@YYYY-MM-DD.yang" and the same with ".yin".
 */
typedef struct yc_cand_s {
    char *yc_path;
    char yc_rev[YC_DATE_LEN + 1]; /* Revision from the file name */
    int yc_dated;		/* File name has a revision */
    int yc_bundled;
    int yc_yin;
} yc_cand_t;

static int
yc_load_is_date (const char *cp)
{
    unsigned i;

    for (i = 0; i < YC_DATE_LEN; i++) {
        if (i == 4 || i == 7) {
            if (cp[i] != '-')
                return 0;
        } else if (cp[i] < '0' || cp[i] > '9')
            return 0;
    }

    return 1;
}

/* Is "cand" a better pick than "best": dated beats undated, newer wins */
static int
yc_load_cand_better (const yc_cand_t *cand, const yc_cand_t *best)
{
    if (best->yc_path == NULL)
        return 1;
    if (cand->yc_dated != best->yc_dated)
        return cand->yc_dated;
    if (cand->yc_dated)
        return strcmp(cand->yc_rev, best->yc_rev) > 0;
    return 0;
}

static void
yc_load_scan_dir (const char *dir, const char *name, const char *want,
                  const char *ext, int bundled, yc_cand_t *bestp)
{
    DIR *dp = opendir(dir);
    struct dirent *dep;
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);

    if (dp == NULL)
        return;

    while ((dep = readdir(dp)) != NULL) {
        const char *fn = dep->d_name;
        size_t flen = strlen(fn);
        yc_cand_t cand;

        if (strncmp(fn, name, nlen) != 0 || flen < nlen + elen
                || strcmp(fn + flen - elen, ext) != 0)
            continue;

        memset(&cand, 0, sizeof(cand));
        if (flen == nlen + elen) {
            /* name.yang: no revision */
        } else if (fn[nlen] == '@' && flen == nlen + 1 + YC_DATE_LEN + elen
                   && yc_load_is_date(fn + nlen + 1)) {
            memcpy(cand.yc_rev, fn + nlen + 1, YC_DATE_LEN);
            cand.yc_dated = 1;
        } else
            continue;

        if (want && cand.yc_dated && strcmp(want, cand.yc_rev) != 0)
            continue;

        cand.yc_bundled = bundled;
        cand.yc_yin = strcmp(ext, ".yin") == 0;
        if (!yc_load_cand_better(&cand, bestp))
            continue;

        if (asprintf(&cand.yc_path, "%s/%s", dir, fn) < 0)
            continue;

        free(bestp->yc_path);
        *bestp = cand;
    }

    closedir(dp);
}

static void
yc_load_scan (yc_modset_t *msp, const char *name, const char *want,
              const char *ext, yc_cand_t *bestp)
{
    unsigned i;
    char *env = getenv("YANG_MODPATH");

    for (i = 0; i < msp->yms_pdirs.ysl_count; i++)
        yc_load_scan_dir(msp->yms_pdirs.ysl_items[i], name, want, ext, 0,
                         bestp);

    if (env && *env) {
        char *copy = strdup(env);
        char *cp, *next;

        for (cp = copy; cp && *cp; cp = next) {
            next = strchr(cp, ':');
            if (next)
                *next++ = '\0';
            if (*cp)
                yc_load_scan_dir(cp, name, want, ext, 0, bestp);
        }
        free(copy);
    }

    for (i = 0; i < msp->yms_fdirs.ysl_count; i++)
        yc_load_scan_dir(msp->yms_fdirs.ysl_items[i], name, want, ext, 0,
                         bestp);

    yc_load_scan_dir(YANGC_MODDIR, name, want, ext, 1, bestp);
}

/* Find the best file for a module; return false if there is none */
static int
yc_load_search (yc_modset_t *msp, const char *name, const char *want,
                yc_cand_t *bestp)
{
    memset(bestp, 0, sizeof(*bestp));

    yc_load_scan(msp, name, want, ".yang", bestp);
    if (bestp->yc_path == NULL)
        yc_load_scan(msp, name, want, ".yin", bestp);

    return bestp->yc_path != NULL;
}

/*
 * Modules in the set.
 */
static yc_modinfo_t *
yc_load_find (yc_modset_t *msp, const char *name, const char *rev, int sub)
{
    yc_modinfo_t *best = NULL;
    unsigned i;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (!!(mip->ymi_flags & YMF_SUBMODULE) != sub
                || strcmp(mip->ymi_name, name) != 0)
            continue;

        if (rev) {
            if (mip->ymi_revision && strcmp(mip->ymi_revision, rev) == 0)
                return mip;
            continue;
        }

        /* No revision asked for: an implemented one wins, else newest */
        if (best == NULL)
            best = mip;
        else if (mip->ymi_flags & YMF_IMPLEMENTED) {
            if (!(best->ymi_flags & YMF_IMPLEMENTED))
                best = mip;
        } else if (!(best->ymi_flags & YMF_IMPLEMENTED)
                   && mip->ymi_revision
                   && (best->ymi_revision == NULL
                       || strcmp(mip->ymi_revision, best->ymi_revision) > 0))
            best = mip;
    }

    return best;
}

static void
yc_modinfo_free (yc_modinfo_t *mip)
{
    unsigned i;

    if (mip == NULL)
        return;

    for (i = 0; i < mip->ymi_prefix_count; i++)
        free(mip->ymi_prefixes[i].yp_prefix);

    yc_diag_clean(&mip->ymi_diag);
    free(mip->ymi_prefixes);
    free(mip->ymi_refs);
    free(mip->ymi_path);
    free(mip->ymi_name);
    free(mip->ymi_revision);
    free(mip->ymi_namespace);
    free(mip->ymi_prefix);
    free(mip->ymi_belongs_name);
    free(mip);
}

static nus_name_id_t
yc_load_name (yc_db_t *dbp, const char *str)
{
    if (str == NULL)
        return nus_name_id_null_atom();
    return nus_namepool_atom(dbp->yd_work, str, TRUE);
}

/* Pull the header of a checked module or submodule into "mip" */
static void
yc_load_header (yc_modset_t *msp, yc_modinfo_t *mip)
{
    yc_db_t *dbp = msp->yms_db;
    yc_stmt_t *rsp = yc_stmt_addr(dbp, mip->ymi_root);
    yc_stmt_id_t id;

    mip->ymi_name = strdup(yc_stmt_arg(dbp, rsp) ?: "");
    mip->ymi_version = yc_stmt_version(dbp, mip->ymi_root);

    if (rsp->ys_kw == YC_KW_SUBMODULE) {
        mip->ymi_flags |= YMF_SUBMODULE;

        id = yc_load_child(dbp, mip->ymi_root, YC_KW_BELONGS_TO);
        if (!yc_stmt_id_is_null(id)) {
            const char *bname = yc_stmt_arg(dbp, yc_stmt_addr(dbp, id));
            const char *pfx = yc_load_child_arg(dbp, id, YC_KW_PREFIX);

            if (bname)
                mip->ymi_belongs_name = strdup(bname);
            if (pfx)
                mip->ymi_prefix = strdup(pfx);
        }
    } else {
        const char *cp = yc_load_child_arg(dbp, mip->ymi_root,
                                           YC_KW_NAMESPACE);
        if (cp)
            mip->ymi_namespace = strdup(cp);
        cp = yc_load_child_arg(dbp, mip->ymi_root, YC_KW_PREFIX);
        if (cp)
            mip->ymi_prefix = strdup(cp);
    }

    /* The newest revision; the grammar wants them newest first, but
     * published modules do not always comply */
    for (id = rsp->ys_child; !yc_stmt_id_is_null(id);
             id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *csp = yc_stmt_addr(dbp, id);
        const char *rev = yc_stmt_arg(dbp, csp);

        if (csp->ys_kw != YC_KW_REVISION || rev == NULL)
            continue;
        if (mip->ymi_revision == NULL || strcmp(rev, mip->ymi_revision) > 0) {
            free(mip->ymi_revision);
            mip->ymi_revision = strdup(rev);
        }
    }
}

/* Make the db record of a module */
static void
yc_load_record (yc_modset_t *msp, yc_modinfo_t *mip)
{
    yc_db_t *dbp = msp->yms_db;
    yc_module_t *ymp = yc_module_alloc(dbp, &mip->ymi_id);

    if (ymp == NULL)
        return;

    ymp->ym_version = mip->ymi_version;
    ymp->ym_flags = mip->ymi_flags;
    ymp->ym_name = yc_load_name(dbp, mip->ymi_name);
    ymp->ym_revision = yc_load_name(dbp, mip->ymi_revision);
    ymp->ym_namespace = yc_load_name(dbp, mip->ymi_namespace);
    ymp->ym_prefix = yc_load_name(dbp, mip->ymi_prefix);
    ymp->ym_belongs = yc_module_id_null_atom();
    ymp->ym_root = mip->ymi_root;
}

/* Copy the loader's view of a module back to its db record */
static void
yc_load_sync (yc_modset_t *msp, yc_modinfo_t *mip)
{
    yc_module_t *ymp = yc_module_addr(msp->yms_db, mip->ymi_id);

    ymp->ym_flags = mip->ymi_flags;
    if (mip->ymi_belongs)
        ymp->ym_belongs = mip->ymi_belongs->ymi_id;
}

/*
 * Load one file into the set.  "want" is the revision a request
 * named, if any.  A module already loaded is returned as is.
 */
static yc_modinfo_t *
yc_load_path (yc_modset_t *msp, const char *path, int bundled)
{
    yc_db_t *dbp = msp->yms_db;
    yc_modinfo_t *mip = calloc(1, sizeof(*mip));

    if (mip == NULL)
        return NULL;

    mip->ymi_path = strdup(path);
    yc_diag_init(&mip->ymi_diag, mip->ymi_path);
    if (bundled)
        mip->ymi_flags |= YMF_BUNDLED;

    mip->ymi_root = yc_parse_file(dbp, path, &mip->ymi_diag);
    if (!yc_stmt_id_is_null(mip->ymi_root) && mip->ymi_diag.ydg_errors == 0)
        yc_grammar_check(dbp, mip->ymi_root, msp->yms_gflags,
                         &mip->ymi_diag);

    if (yc_stmt_id_is_null(mip->ymi_root) || mip->ymi_diag.ydg_errors) {
        /* Keep the messages, but there is nothing usable to record */
        mip->ymi_flags |= YMF_ERROR;
        mip->ymi_name = strdup(path);
        mip->ymi_deps_done = 1;
    } else
        yc_load_header(msp, mip);

    if (!(mip->ymi_flags & YMF_ERROR)) {
        yc_modinfo_t *oldp = yc_load_find(msp, mip->ymi_name,
                                          mip->ymi_revision,
                                          !!(mip->ymi_flags & YMF_SUBMODULE));

        /* The same module loaded twice (named twice, or by name too) */
        if (oldp && (mip->ymi_revision != NULL || oldp->ymi_revision == NULL)
                && !(oldp->ymi_flags & YMF_ERROR)) {
            yc_diag_clean(&mip->ymi_diag);
            if (strcmp(oldp->ymi_path, path) != 0)
                yc_diag_add(&msp->yms_diag, YC_DIAG_WARNING, 0, 0,
                            "'%s' has the same module and revision as '%s'; "
                            "using the first", path, oldp->ymi_path);
            yc_modinfo_free(mip);
            return oldp;
        }

        yc_load_record(msp, mip);
    }

    if (yc_array_grow((void **) &msp->yms_mods, &msp->yms_max,
                      msp->yms_count, sizeof(*msp->yms_mods)) < 0) {
        yc_modinfo_free(mip);
        return NULL;
    }

    msp->yms_mods[msp->yms_count++] = mip;
    return mip;
}

/*
 * Find a module a statement asked for: one already loaded, or the
 * best file on the search path.  Returns NULL, with a message, when
 * there is none.
 */
static yc_modinfo_t *
yc_load_resolve (yc_modset_t *msp, yc_modinfo_t *from, yc_stmt_id_t stmt,
                 const char *name, const char *rev, int sub)
{
    yc_db_t *dbp = msp->yms_db;
    const char *what = sub ? "submodule" : "module";
    yc_modinfo_t *mip = yc_load_find(msp, name, rev, sub);
    yc_cand_t cand;

    if (mip && (rev || sub || (mip->ymi_flags & YMF_IMPLEMENTED)))
        return mip;

    if (!yc_load_search(msp, name, rev, &cand)) {
        if (mip)                /* Nothing newer on the path */
            return mip;
        if (rev)
            yc_load_diag(from, YC_DIAG_ERROR, dbp, stmt,
                         "%s '%s' revision '%s' not found", what, name, rev);
        else
            yc_load_diag(from, YC_DIAG_ERROR, dbp, stmt,
                         "%s '%s' not found", what, name);
        return NULL;
    }

    /* A loaded module that is as new as the file wins */
    if (mip && cand.yc_dated && mip->ymi_revision
            && strcmp(cand.yc_rev, mip->ymi_revision) <= 0) {
        free(cand.yc_path);
        return mip;
    }

    mip = yc_load_path(msp, cand.yc_path, cand.yc_bundled);
    free(cand.yc_path);
    if (mip == NULL)
        return NULL;

    if (mip->ymi_flags & YMF_ERROR) {
        yc_load_diag(from, YC_DIAG_ERROR, dbp, stmt,
                     "cannot load %s '%s' ('%s')", what, name,
                     mip->ymi_path);
        return NULL;
    }

    if (strcmp(mip->ymi_name, name) != 0) {
        yc_load_diag(from, YC_DIAG_ERROR, dbp, stmt,
                     "file '%s' holds %s '%s', not '%s'", mip->ymi_path,
                     what, mip->ymi_name, name);
        return NULL;
    }

    if (rev && (mip->ymi_revision == NULL
                || strcmp(mip->ymi_revision, rev) != 0)) {
        yc_load_diag(from, YC_DIAG_ERROR, dbp, stmt,
                     "%s '%s' revision '%s' not found (file '%s' has '%s')",
                     what, name, rev, mip->ymi_path,
                     mip->ymi_revision ?: "no revision");
        return NULL;
    }

    if (cand.yc_dated && (mip->ymi_revision == NULL
                          || strcmp(mip->ymi_revision, cand.yc_rev) != 0))
        yc_diag_add(&mip->ymi_diag, YC_DIAG_WARNING, 0, 0,
                    "file name revision '%s' does not match the newest "
                    "revision '%s'", cand.yc_rev,
                    mip->ymi_revision ?: "(none)");

    return mip;
}

/* Add an entry to the file's prefix map, reporting a duplicate */
static void
yc_load_add_prefix (yc_modset_t *msp, yc_modinfo_t *mip, const char *pfx,
                    yc_modinfo_t *target, yc_stmt_id_t stmt)
{
    unsigned i;

    for (i = 0; i < mip->ymi_prefix_count; i++) {
        yc_prefix_t *ypp = &mip->ymi_prefixes[i];

        if (strcmp(ypp->yp_prefix, pfx) != 0)
            continue;

        yc_load_diag(mip, YC_DIAG_ERROR, msp->yms_db, stmt,
                     "prefix '%s' is already used by %s", pfx,
                     ypp->yp_mod ? "an import" : "the module itself");
        return;
    }

    if (yc_array_grow((void **) &mip->ymi_prefixes, &mip->ymi_prefix_max,
                      mip->ymi_prefix_count, sizeof(*mip->ymi_prefixes)) < 0)
        return;

    yc_prefix_t *ypp = &mip->ymi_prefixes[mip->ymi_prefix_count++];
    ypp->yp_prefix = strdup(pfx);
    ypp->yp_mod = target;
    ypp->yp_stmt = stmt;
}

static void
yc_load_add_ref (yc_modinfo_t *mip, yc_modinfo_t *target, yc_stmt_id_t stmt,
                 int import)
{
    if (yc_array_grow((void **) &mip->ymi_refs, &mip->ymi_ref_max,
                      mip->ymi_ref_count, sizeof(*mip->ymi_refs)) < 0)
        return;

    yc_modref_t *ymrp = &mip->ymi_refs[mip->ymi_ref_count++];
    ymrp->ymr_mod = target;
    ymrp->ymr_stmt = stmt;
    ymrp->ymr_import = import;
}

/* Checks on an include of a submodule */
static int
yc_load_check_include (yc_modset_t *msp, yc_modinfo_t *mip,
                       yc_stmt_id_t stmt, yc_modinfo_t *sub)
{
    yc_db_t *dbp = msp->yms_db;
    const char *parent = (mip->ymi_flags & YMF_SUBMODULE)
        ? mip->ymi_belongs_name : mip->ymi_name;

    if (!(sub->ymi_flags & YMF_SUBMODULE)) {
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, stmt,
                     "'%s' is a module, not a submodule", sub->ymi_name);
        return -1;
    }

    if (parent && sub->ymi_belongs_name
            && strcmp(parent, sub->ymi_belongs_name) != 0) {
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, stmt,
                     "submodule '%s' belongs to '%s', not '%s'",
                     sub->ymi_name, sub->ymi_belongs_name, parent);
        return -1;
    }

    if (sub->ymi_version != mip->ymi_version) {
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, stmt,
                     "yang-version of submodule '%s' (%s) differs from "
                     "'%s' (%s)", sub->ymi_name,
                     sub->ymi_version == YC_VERSION_1_1 ? "1.1" : "1",
                     mip->ymi_name,
                     mip->ymi_version == YC_VERSION_1_1 ? "1.1" : "1");
        return -1;
    }

    return 0;
}

/* Follow the imports and includes of one file */
static void
yc_load_deps (yc_modset_t *msp, yc_modinfo_t *mip)
{
    yc_db_t *dbp = msp->yms_db;
    yc_stmt_id_t id;

    mip->ymi_deps_done = 1;

    if (mip->ymi_prefix)
        yc_load_add_prefix(msp, mip, mip->ymi_prefix, NULL,
                           yc_load_child(dbp, mip->ymi_root,
                              (mip->ymi_flags & YMF_SUBMODULE)
                              ? YC_KW_BELONGS_TO : YC_KW_PREFIX));

    id = yc_stmt_addr(dbp, mip->ymi_root)->ys_child;
    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *name = yc_stmt_arg(dbp, ysp);
        int import = ysp->ys_kw == YC_KW_IMPORT;
        yc_modinfo_t *target;

        if ((!import && ysp->ys_kw != YC_KW_INCLUDE) || name == NULL)
            continue;

        target = yc_load_resolve(msp, mip, id, name,
                                 yc_load_child_arg(dbp, id,
                                                   YC_KW_REVISION_DATE),
                                 !import);
        if (target == NULL)
            continue;

        if (import) {
            const char *pfx = yc_load_child_arg(dbp, id, YC_KW_PREFIX);

            if (target->ymi_flags & YMF_SUBMODULE) {
                yc_load_diag(mip, YC_DIAG_ERROR, dbp, id,
                             "'%s' is a submodule and cannot be imported",
                             name);
                continue;
            }
            if (pfx)
                yc_load_add_prefix(msp, mip, pfx, target, id);
        } else if (yc_load_check_include(msp, mip, id, target) < 0)
            continue;

        yc_load_add_ref(mip, target, id, import);
    }
}

/* Read the dependencies of every module not yet done */
static void
yc_load_drain (yc_modset_t *msp)
{
    /* The array can grow while we work, so index it each time */
    while (msp->yms_next < msp->yms_count) {
        yc_modinfo_t *mip = msp->yms_mods[msp->yms_next++];

        if (!mip->ymi_deps_done)
            yc_load_deps(msp, mip);
    }
}

/*
 * Import and include cycles: a depth-first walk of the references,
 * with a mark for the modules on the current path.
 */
static void
yc_load_cycle_walk (yc_modset_t *msp, yc_modinfo_t *mip)
{
    unsigned i, j;

    mip->ymi_color = 1;
    msp->yms_stack[msp->yms_depth++] = mip;

    for (i = 0; i < mip->ymi_ref_count; i++) {
        yc_modref_t *ymrp = &mip->ymi_refs[i];
        yc_modinfo_t *next = ymrp->ymr_mod;

        if (next->ymi_color == 0) {
            yc_load_cycle_walk(msp, next);
            continue;
        }
        if (next->ymi_color != 1)
            continue;

        /* Back to a module on the path: list the cycle */
        char buf[256];
        char list[1024];
        size_t len = 0;

        list[0] = '\0';
        for (j = 0; j < msp->yms_depth; j++)
            if (msp->yms_stack[j] == next)
                break;
        for (; j < msp->yms_depth; j++) {
            len += snprintf(list + len, sizeof(list) - len, "%s -> ",
                            yc_modinfo_label(msp->yms_stack[j], buf,
                                             sizeof(buf)));
            if (len >= sizeof(list))
                len = sizeof(list) - 1;
        }
        yc_load_diag(mip, YC_DIAG_ERROR, msp->yms_db, ymrp->ymr_stmt,
                     "%s cycle: %s%s", ymrp->ymr_import ? "import"
                     : "include", list,
                     yc_modinfo_label(next, buf, sizeof(buf)));
    }

    msp->yms_depth -= 1;
    mip->ymi_color = 2;
}

static void
yc_load_cycles (yc_modset_t *msp)
{
    unsigned i;

    msp->yms_stack = calloc(msp->yms_count + 1, sizeof(*msp->yms_stack));
    if (msp->yms_stack == NULL)
        return;

    for (i = 0; i < msp->yms_count; i++)
        if (msp->yms_mods[i]->ymi_color == 0)
            yc_load_cycle_walk(msp, msp->yms_mods[i]);

    free(msp->yms_stack);
    msp->yms_stack = NULL;
}

/* Find the loaded module (not submodule) that includes a submodule */
static yc_modinfo_t *
yc_load_includer (yc_modset_t *msp, yc_modinfo_t *sub)
{
    unsigned i, j;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        for (j = 0; j < mip->ymi_ref_count; j++) {
            yc_modref_t *ymrp = &mip->ymi_refs[j];

            if (ymrp->ymr_import || ymrp->ymr_mod != sub)
                continue;
            if (!(mip->ymi_flags & YMF_SUBMODULE))
                return mip;
            if (mip->ymi_belongs)
                return mip->ymi_belongs;
        }
    }

    return NULL;
}

/* Set the parent module of every submodule we can place */
static void
yc_load_parents (yc_modset_t *msp)
{
    unsigned i;
    int changed;

    do {
        changed = 0;
        for (i = 0; i < msp->yms_count; i++) {
            yc_modinfo_t *mip = msp->yms_mods[i];

            if (!(mip->ymi_flags & YMF_SUBMODULE) || mip->ymi_belongs)
                continue;
            mip->ymi_belongs = yc_load_includer(msp, mip);
            if (mip->ymi_belongs)
                changed = 1;
        }
    } while (changed);
}

/* Decide implemented or import-only for every module (3.3) */
static void
yc_load_roles (yc_modset_t *msp)
{
    unsigned i, j;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (mip->ymi_flags & YMF_SUBMODULE) {
            if (mip->ymi_belongs == NULL
                    && !(mip->ymi_flags & YMF_ERROR))
                yc_diag_add(&mip->ymi_diag, YC_DIAG_WARNING, 0, 0,
                            "submodule '%s' is not included by any loaded "
                            "module", mip->ymi_name);
            if (mip->ymi_belongs
                    && (mip->ymi_belongs->ymi_flags & YMF_IMPLEMENTED))
                mip->ymi_flags |= YMF_IMPLEMENTED;
        }

        if (!(mip->ymi_flags & YMF_IMPLEMENTED))
            mip->ymi_flags |= YMF_IMPORT_ONLY;
        else
            mip->ymi_flags &= ~YMF_IMPORT_ONLY;
    }

    /* Only one revision of a module may be implemented (7950 5.6.5) */
    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];
        char buf1[256], buf2[256];

        if (!(mip->ymi_flags & YMF_IMPLEMENTED)
                || (mip->ymi_flags & YMF_SUBMODULE))
            continue;

        for (j = 0; j < i; j++) {
            yc_modinfo_t *oldp = msp->yms_mods[j];

            if ((oldp->ymi_flags & YMF_IMPLEMENTED)
                    && !(oldp->ymi_flags & YMF_SUBMODULE)
                    && strcmp(oldp->ymi_name, mip->ymi_name) == 0)
                yc_diag_add(&msp->yms_diag, YC_DIAG_ERROR, 0, 0,
                            "module '%s' is implemented in two revisions: "
                            "'%s' and '%s'", mip->ymi_name,
                            yc_modinfo_label(oldp, buf1, sizeof(buf1)),
                            yc_modinfo_label(mip, buf2, sizeof(buf2)));
        }
    }
}

/* Namespaces name one module (3.2) */
static void
yc_load_namespaces (yc_modset_t *msp)
{
    unsigned i, j;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                || mip->ymi_namespace == NULL)
            continue;

        for (j = 0; j < i; j++) {
            yc_modinfo_t *oldp = msp->yms_mods[j];

            if ((oldp->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                    || oldp->ymi_namespace == NULL
                    || strcmp(oldp->ymi_name, mip->ymi_name) == 0
                    || strcmp(oldp->ymi_namespace, mip->ymi_namespace) != 0)
                continue;

            yc_load_diag(mip, YC_DIAG_ERROR, msp->yms_db,
                         yc_load_child(msp->yms_db, mip->ymi_root,
                                       YC_KW_NAMESPACE),
                         "namespace '%s' is also used by module '%s'",
                         mip->ymi_namespace, oldp->ymi_name);
            break;
        }
    }
}

yc_modset_t *
yc_modset_open (yc_db_t *dbp, unsigned gflags)
{
    yc_modset_t *msp = calloc(1, sizeof(*msp));

    if (msp == NULL)
        return NULL;

    msp->yms_db = dbp;
    msp->yms_gflags = gflags;
    yc_diag_init(&msp->yms_diag, "yangc");
    return msp;
}

void
yc_modset_close (yc_modset_t *msp)
{
    unsigned i;

    if (msp == NULL)
        return;

    for (i = 0; i < msp->yms_count; i++)
        yc_modinfo_free(msp->yms_mods[i]);

    yc_diag_clean(&msp->yms_diag);
    yc_strlist_clean(&msp->yms_pdirs);
    yc_strlist_clean(&msp->yms_fdirs);
    yc_strlist_clean(&msp->yms_implement);
    free(msp->yms_mods);
    free(msp);
}

void
yc_modset_add_path (yc_modset_t *msp, const char *dir)
{
    yc_strlist_add(&msp->yms_pdirs, dir);
}

void
yc_modset_add_implemented (yc_modset_t *msp, const char *name)
{
    yc_strlist_add(&msp->yms_implement, name);
}

yc_modinfo_t *
yc_modset_load_file (yc_modset_t *msp, const char *path)
{
    char *copy = strdup(path);
    unsigned i;
    yc_modinfo_t *mip;

    /* The file's own directory is searched for what it needs */
    if (copy) {
        const char *dir = dirname(copy);

        for (i = 0; i < msp->yms_fdirs.ysl_count; i++)
            if (strcmp(msp->yms_fdirs.ysl_items[i], dir) == 0)
                break;
        if (i == msp->yms_fdirs.ysl_count)
            yc_strlist_add(&msp->yms_fdirs, dir);
        free(copy);
    }

    mip = yc_load_path(msp, path, 0);
    if (mip && !(mip->ymi_flags & YMF_ERROR))
        mip->ymi_flags |= YMF_IMPLEMENTED;

    return mip;
}

void
yc_modset_run (yc_modset_t *msp)
{
    unsigned i;

    /* Implementation requests first, so they win unspecified imports */
    for (i = 0; i < msp->yms_implement.ysl_count; i++) {
        char *name = strdup(msp->yms_implement.ysl_items[i]);
        char *rev = name ? strchr(name, '@') : NULL;
        yc_modinfo_t scratch;
        yc_modinfo_t *mip;

        if (name == NULL)
            continue;
        if (rev)
            *rev++ = '\0';

        /* Messages for a module that is not found go to the set */
        memset(&scratch, 0, sizeof(scratch));
        yc_diag_init(&scratch.ymi_diag, "yangc");
        mip = yc_load_resolve(msp, &scratch, yc_stmt_id_null_atom(), name,
                              rev, 0);
        if (mip && !(mip->ymi_flags & YMF_ERROR))
            mip->ymi_flags |= YMF_IMPLEMENTED;
        else if (mip == NULL && scratch.ymi_diag.ydg_errors == 0)
            yc_diag_add(&msp->yms_diag, YC_DIAG_ERROR, 0, 0,
                        "cannot implement '%s'", msp->yms_implement
                        .ysl_items[i]);

        for (unsigned j = 0; j < scratch.ymi_diag.ydg_count; j++)
            yc_diag_add(&msp->yms_diag, scratch.ymi_diag.ydg_items[j]
                        .ydi_level, 0, 0, "%s -i %s",
                        scratch.ymi_diag.ydg_items[j].ydi_msg,
                        msp->yms_implement.ysl_items[i]);
        yc_diag_clean(&scratch.ymi_diag);
        free(name);
    }

    yc_load_drain(msp);
    yc_load_cycles(msp);
    yc_load_parents(msp);
    yc_load_roles(msp);
    yc_load_namespaces(msp);

    for (i = 0; i < msp->yms_count; i++)
        if (!(msp->yms_mods[i]->ymi_flags & YMF_ERROR))
            yc_load_sync(msp, msp->yms_mods[i]);
}

unsigned
yc_modset_flush (yc_modset_t *msp, FILE *fp)
{
    unsigned i, errors = msp->yms_diag.ydg_errors;

    yc_diag_flush(&msp->yms_diag, fp);

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        yc_diag_flush(&mip->ymi_diag, fp);
        errors += mip->ymi_diag.ydg_errors;
    }

    return errors;
}

/* Can "from" see the definitions of "to" (7950 sec 5.1, 6020 sec 5.1)? */
int
yc_modset_sees (yc_modset_t *msp UNUSED, yc_modinfo_t *from,
                yc_modinfo_t *to)
{
    unsigned i;

    if (from == to)
        return 1;

    for (i = 0; i < from->ymi_ref_count; i++)
        if (!from->ymi_refs[i].ymr_import && from->ymi_refs[i].ymr_mod == to)
            return 1;

    /* In 1.1 the module and its submodules see each other */
    if (from->ymi_version == YC_VERSION_1_1) {
        yc_modinfo_t *fam = (from->ymi_flags & YMF_SUBMODULE)
            ? from->ymi_belongs : from;
        yc_modinfo_t *tam = (to->ymi_flags & YMF_SUBMODULE)
            ? to->ymi_belongs : to;

        return fam != NULL && fam == tam;
    }

    return 0;
}

static void
yc_dump_flags (yc_modinfo_t *mip, FILE *fp)
{
    fprintf(fp, " (%s%s%s",
            (mip->ymi_flags & YMF_SUBMODULE) ? "submodule, " : "",
            (mip->ymi_flags & YMF_IMPLEMENTED) ? "implemented"
            : "import-only",
            (mip->ymi_flags & YMF_BUNDLED) ? ", bundled" : "");
    fprintf(fp, ")");
}

void
yc_modset_dump (yc_modset_t *msp, FILE *fp)
{
    unsigned i, j;
    char buf[256];

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];
        char *copy;

        if (mip->ymi_flags & YMF_ERROR)
            continue;

        fprintf(fp, "%s %s", (mip->ymi_flags & YMF_SUBMODULE)
                ? "submodule" : "module",
                yc_modinfo_label(mip, buf, sizeof(buf)));
        yc_dump_flags(mip, fp);
        fprintf(fp, "\n");

        copy = strdup(mip->ymi_path);
        fprintf(fp, "    file: %s\n", copy ? basename(copy) : "?");
        free(copy);

        if (mip->ymi_namespace)
            fprintf(fp, "    namespace: %s\n", mip->ymi_namespace);
        if (mip->ymi_belongs_name)
            fprintf(fp, "    belongs-to: %s%s\n", mip->ymi_belongs_name,
                    mip->ymi_belongs ? "" : " (not found)");
        fprintf(fp, "    prefix: %s\n", mip->ymi_prefix ?: "(none)");
        fprintf(fp, "    yang-version: %s\n",
                mip->ymi_version == YC_VERSION_1_1 ? "1.1" : "1");

        for (j = 0; j < mip->ymi_prefix_count; j++) {
            yc_prefix_t *ypp = &mip->ymi_prefixes[j];

            if (ypp->yp_mod)
                fprintf(fp, "    import %s: %s\n", ypp->yp_prefix,
                        yc_modinfo_label(ypp->yp_mod, buf, sizeof(buf)));
        }

        for (j = 0; j < mip->ymi_ref_count; j++)
            if (!mip->ymi_refs[j].ymr_import)
                fprintf(fp, "    include: %s\n",
                        yc_modinfo_label(mip->ymi_refs[j].ymr_mod, buf,
                                         sizeof(buf)));

        for (j = 0; j < msp->yms_count; j++) {
            yc_modinfo_t *other = msp->yms_mods[j];

            if (other != mip && (other->ymi_flags & YMF_SUBMODULE)
                    && !(other->ymi_flags & YMF_ERROR)
                    && yc_modset_sees(msp, mip, other))
                fprintf(fp, "    sees: %s\n", other->ymi_name);
        }
    }
}

/*
 * Extension and prefix lookups for the YIN writer.
 */

/* Find an extension statement in a module or what it includes */
static yc_stmt_id_t
yc_load_find_ext (yc_db_t *dbp, yc_modinfo_t *mip, const char *name)
{
    unsigned i;
    yc_stmt_id_t id = yc_stmt_addr(dbp, mip->ymi_root)->ys_child;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *arg = yc_stmt_arg(dbp, ysp);

        if (ysp->ys_kw == YC_KW_EXTENSION && arg && strcmp(arg, name) == 0)
            return id;
    }

    for (i = 0; i < mip->ymi_ref_count; i++) {
        if (mip->ymi_refs[i].ymr_import || mip->ymi_refs[i].ymr_mod == NULL)
            continue;
        id = yc_load_find_ext(dbp, mip->ymi_refs[i].ymr_mod, name);
        if (!yc_stmt_id_is_null(id))
            return id;
    }

    return yc_stmt_id_null_atom();
}

/* Return the module a prefix names, as seen from "mip" */
static yc_modinfo_t *
yc_load_prefix_mod (yc_modinfo_t *mip, const char *pfx)
{
    unsigned i;

    for (i = 0; i < mip->ymi_prefix_count; i++) {
        yc_prefix_t *ypp = &mip->ymi_prefixes[i];

        if (strcmp(ypp->yp_prefix, pfx) == 0)
            return ypp->yp_mod ?: mip;
    }

    return NULL;
}

static const char *
yc_load_ops_ext_arg (void *ctx, const char *keyword, int *elementp)
{
    yc_modset_ops_t *ymop = ctx;
    yc_db_t *dbp = ymop->ymo_set->yms_db;
    const char *colon = strchr(keyword, ':');
    char *pfx = strndup(keyword, colon - keyword);
    yc_modinfo_t *target = pfx ? yc_load_prefix_mod(ymop->ymo_mod, pfx) : NULL;
    yc_stmt_id_t id = yc_stmt_id_null_atom();

    free(pfx);
    if (target == NULL)
        return NULL;

    /* A submodule's own prefix names the module it belongs to */
    id = yc_load_find_ext(dbp, target, colon + 1);
    if (yc_stmt_id_is_null(id) && target->ymi_belongs)
        id = yc_load_find_ext(dbp, target->ymi_belongs, colon + 1);
    if (yc_stmt_id_is_null(id))
        return NULL;

    yc_stmt_id_t aid = yc_load_child(dbp, id, YC_KW_ARGUMENT);
    if (yc_stmt_id_is_null(aid))
        return NULL;

    const char *yin = yc_load_child_arg(dbp, aid, YC_KW_YIN_ELEMENT);
    *elementp = yin && strcmp(yin, "true") == 0;
    return yc_stmt_arg(dbp, yc_stmt_addr(dbp, aid));
}

static const char *
yc_load_ops_prefix_ns (void *ctx, const char *prefix)
{
    yc_modset_ops_t *ymop = ctx;
    yc_modinfo_t *target = yc_load_prefix_mod(ymop->ymo_mod, prefix);

    if (target && target->ymi_belongs)
        target = target->ymi_belongs;
    return target ? target->ymi_namespace : NULL;
}

/* Fill in ops that resolve extensions and prefixes as "mip" sees them */
void
yc_modset_yin_ops (yc_modset_t *msp, yc_modinfo_t *mip,
                   yc_modset_ops_t *ctxp, yc_yin_ops_t *opsp)
{
    ctxp->ymo_set = msp;
    ctxp->ymo_mod = mip;
    opsp->yyo_ctx = ctxp;
    opsp->yyo_ext_arg = yc_load_ops_ext_arg;
    opsp->yyo_prefix_ns = yc_load_ops_prefix_ns;
}
