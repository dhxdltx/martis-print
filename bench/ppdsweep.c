/*
 * ppdsweep.c -- dump the PPD fields SpliX consumes, one line per file.
 *
 * Compiled twice: once against real libcups and once against our
 * replacement layer (printserver-spl/src/compat).  The two outputs must
 * be identical for every PPD in the SpliX tree, otherwise the daemon
 * would pick different QPDL dialects than the reference implementation.
 */
#include <cups/ppd.h>
#include <stdio.h>
#include <string.h>

static const char *attr(ppd_file_t *p, const char *name, const char *spec)
{
    ppd_attr_t *a = ppdFindAttr(p, name, spec);
    return a && a->value ? a->value : "-";
}

int main(int argc, char **argv)
{
    int i;

    for (i = 1; i < argc; i++) {
        ppd_file_t *p = ppdOpenFile(argv[i]);
        ppd_choice_t *c;
        ppd_size_t *s = NULL;
        const char *base = strrchr(argv[i], '/');

        base = base ? base + 1 : argv[i];
        if (!p) {
            printf("%s|OPENFAIL\n", base);
            continue;
        }
        ppdMarkDefaults(p);
        c = ppdFindMarkedChoice(p, "PageSize");
        if (c)
            s = ppdPageSize(p, c->choice);

        printf("%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%.2f|%.2f|%.2f|%.2f|%.2f|%.2f\n",
               base,
               attr(p, "FileVersion", NULL),
               attr(p, "QPDL", "QPDLVersion"),
               attr(p, "QPDL", "BandSize"),
               attr(p, "General", "DocHeaderValues"),
               attr(p, "PJL", "BeginPJL"),
               attr(p, "PJL", "EndPJL"),
               attr(p, "ModelName", NULL),
               attr(p, "Manufacturer", NULL),
               attr(p, "ColorDevice", NULL),
               c ? c->choice : "-",
               s ? s->width : 0.0, s ? s->length : 0.0,
               s ? s->left : 0.0, s ? s->bottom : 0.0,
               s ? s->right : 0.0, s ? s->top : 0.0);
        ppdClose(p);
    }
    return 0;
}
