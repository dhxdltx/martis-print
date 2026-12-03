/* test-only: probe how real CUPS treats option ("choice") lines such as
 * "*PageSize A4/A4: "<</PageSize[595 842]>>"", because SpliX relies on
 * ppdFindAttr(name, NULL) NOT returning them -- it wants the marked choice
 * name instead, which only ppdFindMarkedChoice() gives. */
#include <cups/ppd.h>
#include <stdio.h>

static void show(ppd_file_t *p, const char *name, const char *spec)
{
    ppd_attr_t *a = ppdFindAttr(p, name, spec);
    if (!a) {
        printf("ppdFindAttr(%-12s,%-8s) = NULL\n", name ? name : "NULL",
               spec ? spec : "NULL");
        return;
    }
    printf("ppdFindAttr(%-12s,%-8s) = name='%s' spec='%s' value='%s'\n",
           name ? name : "NULL", spec ? spec : "NULL",
           a->name, a->spec, a->value);
}

int main(int argc, char **argv)
{
    ppd_file_t *p = ppdOpenFile(argv[1]);
    ppd_choice_t *c;

    if (!p) { printf("cannot open\n"); return 1; }
    ppdMarkDefaults(p);

    show(p, "MediaSize", NULL);
    show(p, "PageSize", NULL);
    show(p, "PageRegion", NULL);
    show(p, "Resolution", NULL);
    show(p, "ColorModel", NULL);
    show(p, "QPDL", "BandSize");
    show(p, "Manufacturer", NULL);

    c = ppdFindMarkedChoice(p, "PageSize");
    printf("markedChoice(PageSize) = %s\n", c ? c->choice : "NULL");
    c = ppdFindMarkedChoice(p, "MediaSize");
    printf("markedChoice(MediaSize) = %s\n", c ? c->choice : "NULL");
    ppdClose(p);
    return 0;
}
