/* test-only: probe how real CUPS stores/returns splix's custom PPD attrs, so
 * our replacement layer can copy the behaviour instead of guessing. */
#include <cups/ppd.h>
#include <stdio.h>

static void probe(ppd_file_t *p, const char *what, const char *a, const char *b)
{
    ppd_attr_t *at = a ? ppdFindAttr(p, a, b) : ppdFindAttr(p, b, NULL);
    printf("%-46s -> %s\n", what,
           at ? at->value : "(null)");
    if (at)
        printf("%-46s    name='%s' spec='%s'\n", "", at->name, at->spec);
}

int main(int argc, char **argv)
{
    ppd_file_t *p = ppdOpenFile(argv[1]);
    if (!p) { printf("cannot open\n"); return 1; }

    ppdMarkDefaults(p);
    probe(p, "ppdFindAttr(\"QPDL\",\"BandSize\")", "QPDL", "BandSize");
    probe(p, "ppdFindAttr(\"BandSize\",\"QPDL\")", "BandSize", "QPDL");
    probe(p, "ppdFindAttr(\"General\",\"DocHeaderValues\")", "General", "DocHeaderValues");
    probe(p, "ppdFindAttr(NULL,\"Manufacturer\")", NULL, "Manufacturer");

    ppd_choice_t *c = ppdFindMarkedChoice(p, "PageSize");
    printf("marked PageSize                              -> %s\n", c ? c->choice : "(null)");
    ppd_size_t *s = ppdPageSize(p, c ? c->choice : "A4");
    if (s)
        printf("pageSize %-8s w=%.2f l=%.2f left=%.2f bottom=%.2f right=%.2f top=%.2f\n",
               s->name, s->width, s->length, s->left, s->bottom, s->right, s->top);
    ppdClose(p);
    return 0;
}
