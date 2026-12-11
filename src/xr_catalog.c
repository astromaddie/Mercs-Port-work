#include "xr_menus.h"

#include "mercsscene.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int compare_missions(const void *a, const void *b)
{
    const mercs_vr_mission *left = a, *right = b;
    return strcasecmp(left->scene, right->scene);
}

static bool is_scene(const char *name)
{
    if (!name || strlen(name) != 8 || strcasecmp(name + 4, "SCN1")) return false;
    for (int i = 0; i < 4; ++i)
        if (!isalnum((unsigned char)name[i]) && name[i] != '_') return false;
    return true;
}

int mercs_vr_catalog_load(prj_archive *archive, mercs_vr_catalog *catalog)
{
    *catalog = (mercs_vr_catalog){0};
    const int type = prj_find_type(archive, "BWD");
    if (type < 0) return -1;
    const int symbols = prj_symbol_count(archive, type);
    if (symbols <= 0) return -1;
    mercs_vr_mission *missions = calloc((size_t)symbols, sizeof *missions);
    if (!missions) return -1;

    int count = 0;
    for (int i = 0; i < symbols; ++i) {
        const char *name = prj_symbol_name(archive, type, i);
        if (!is_scene(name)) continue;
        const int status = mercs_shell_scene_player(archive, name, NULL, NULL, 0);
        if (status < 0) continue;
        memcpy(missions[count].scene, name, 9);
        missions[count++].needs_roster = status == 0;
    }
    if (!count) {
        free(missions);
        return -1;
    }

    qsort(missions, (size_t)count, sizeof *missions, compare_missions);
    int unique = 1;
    for (int i = 1; i < count; ++i)
        if (compare_missions(&missions[i], &missions[unique - 1]))
            missions[unique++] = missions[i];
    *catalog = (mercs_vr_catalog){missions, unique};
    return 0;
}
