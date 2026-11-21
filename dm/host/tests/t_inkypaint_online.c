// SPDX-License-Identifier: GPL-3.0-or-later
#include "../hle_bcat.c"
#include "../hle_friends.c"
#include <assert.h>

void hle_bind_system_event(void *event, int autoclear) { (void)event; (void)autoclear; }
void hle_signal_system_event(void *event) { (void)event; }

int main(void) {
    char root[] = "/private/tmp/inkypaint-services.XXXXXX";
    assert(mkdtemp(root));
    assert(chdir(root) == 0);
    assert(mkdir("news", 0700) == 0);
    FILE *fp = fopen("news/latest", "wb");
    assert(fp && fwrite("schedule", 1, 8, fp) == 8 && fclose(fp) == 0);
    assert(symlink("latest", "news/linked") == 0);

    unsetenv("DM_GRID0_BCAT");
    assert(h_bcat_Mount() != RES_OK);
    setenv("DM_GRID0_BCAT", root, 1);
    assert(h_bcat_Mount() == RES_OK);
    char dirs[8][32];
    int n = 0;
    assert(h_bcat_Enumerate(&n, dirs, 8) == RES_OK && n == 1 && !strcmp(dirs[0], "news"));
    bcat_directory dir;
    h_bcat_DirCtor(&dir);
    assert(h_bcat_DirOpen(&dir, "news") == RES_OK);
    bcat_entry records[8];
    assert(h_bcat_DirRead(&dir, &n, records, 8) == RES_OK && n == 1);
    assert(records[0].size == 8 && !strcmp(records[0].name, "latest"));
    h_bcat_DirDtor(&dir);
    intptr_t file;
    h_bcat_FileCtor(&file);
    assert(h_bcat_FileOpen(&file, "news/../latest") != RES_OK);
    assert(h_bcat_FileOpen(&file, "news/linked") != RES_OK);
    assert(h_bcat_FileOpen(&file, "news/latest") == RES_OK);
    char buffer[16] = {0};
    size_t got = 0;
    assert(h_bcat_FileSize(&file) == 8);
    assert(h_bcat_FileRead(&file, &got, 4, buffer, sizeof buffer) == RES_OK && got == 4 && !memcmp(buffer, "dule", 4));
    h_bcat_FileDtor(&file);
    bcat_progress progress;
    h_bcat_ProgressCtor(&progress);
    setenv("DM_GRID0_BCAT_SYNC", "1", 1);
    assert(h_bcat_RequestSync(&progress, "news") == RES_OK);
    assert(h_bcat_ProgressStatus(&progress) == BCAT_DONE && h_bcat_ProgressResult(&progress) == RES_OK);
    h_bcat_Unmount();

    grid0_friend player = {.id = 0xdead, .title = DM_GAME_PROGRAM_ID, .state = 2, .favorite = 1, .nickname = "Ink"};
    player.field[0] = 73;
    fp = fopen("friends", "wb");
    assert(fp && fwrite(&player, sizeof player, 1, fp) == 1 && fclose(fp) == 0);
    uint64_t ids[2] = {0, 0};
    unsetenv("DM_GRID0_FRIENDS");
    assert(h_fr_ListIds(&n, ids, 0, 2, NULL) != RES_OK && n == 0);
    setenv("DM_GRID0_FRIENDS", "friends", 1);
    assert(h_fr_ListIds(&n, ids, 0, 2, NULL) == RES_OK && n == 1 && ids[0] == player.id);
    assert(h_fr_ListIds(&n, ids, 1, 2, NULL) == RES_OK && n == 0);
    uint8_t friend[0x200], profile[0x100], done;
    assert(h_fr_Records(friend, &player.id, 1) == RES_OK);
    assert(!strcmp((const char *)friend + 0x18, "Ink") && friend[0x5c] && friend[0x60] == 73 && friend[0x120]);
    Result context;
    h_fr_AcCtor(&context);
    assert(h_fr_Profiles(&context, profile, &player.id, 1) == RES_OK);
    assert(profile[0xd0] && !strcmp((const char *)profile + 8, "Ink"));
    assert(h_fr_AcDone(&context, &done) == RES_OK && done && h_fr_AcResult(&context) == RES_OK);

    assert(unlink("friends") == 0);
    assert(unlink("news/linked") == 0);
    assert(unlink("news/latest") == 0);
    assert(rmdir("news") == 0);
    assert(chdir("/") == 0 && rmdir(root) == 0);
    puts("t_inkypaint_online: BCAT cache and Grid0+ friend SDK hooks passed");
}
