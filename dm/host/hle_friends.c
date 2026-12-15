// nn::friends (friends / presence / invitations, out of scope): serves snapshots supplied by the launcher.
// Not cut: the getters of Friend / Profile / FriendPresence and the constructors of Friend / Profile / UserPresence (they only read and write the game's own objects and do not go through the service).
// Unless stated otherwise, Result returns RES_FAIL; bool returns false; event pointers get a SystemEvent that is bound to a kernel event and never fires.
#include "hle.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// The launcher publishes the list it fetched from Grid0+ as an atomic snapshot.
typedef struct {
    uint64_t id, title;
    uint32_t state;
    uint8_t favorite;
    char nickname[33];
    uint8_t field[0xc0];
    uint8_t reserved[2];  // 248-byte little-endian record shared with OnlineModel
} grid0_friend;
_Static_assert(sizeof(grid0_friend) == 248, "Grid0+ launcher friend record");

static int read_friends(grid0_friend out[300]) {
    const char *path = getenv("DM_GRID0_FRIENDS");
    if (!path || !*path) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size % sizeof(*out) || st.st_size > 300 * sizeof(*out)) {
        close(fd);
        return -1;
    }
    size_t needed = (size_t)st.st_size, at = 0;
    while (at < needed) {
        ssize_t n = read(fd, (char *)out + at, needed - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += (size_t)n;
    }
    close(fd);
    if (at != needed) return -1;
    int count = (int)(needed / sizeof(*out));
    for (int i = 0; i < count; i++) out[i].nickname[32] = 0;
    return count;
}

static const grid0_friend *find_friend(const grid0_friend *list, int count, uint64_t id) {
    for (int i = 0; i < count; i++) if (list[i].id == id) return &list[i];
    return NULL;
}

static void friend_record(uint8_t *out, const grid0_friend *f) {
    memset(out, 0, 0x200);
    memcpy(out + 0x00, &f->id, 8);
    const uint64_t prefix = UINT64_C(0x1100000000000000);
    memcpy(out + 0x08, &prefix, 8);
    memcpy(out + 0x10, &f->id, 8);
    memcpy(out + 0x18, f->nickname, 32);
    memcpy(out + 0x40, out, 16);
    const int64_t online_time = INT64_MAX;
    memcpy(out + 0x50, &online_time, 8);
    memcpy(out + 0x58, &f->state, 4);
    out[0x5c] = f->state == 2 && f->title == DM_GAME_PROGRAM_ID;
    memcpy(out + 0x60, f->field, 0xc0);
    out[0x120] = f->favorite;
    out[0x128] = 1;
}

HLE_FORCE("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE", "returns the Grid0+ cached friend account IDs", Result,
          h_fr_ListIds, int *count, uint64_t *out, int off, int n, const void *filter) {
    (void)filter;
    if (!count || off < 0 || n < 0 || (n && !out)) return RES_FAIL;
    *count = 0;
    grid0_friend list[300];
    int total = read_friends(list);
    if (total < 0) return RES_FAIL;
    for (int i = off; i < total && *count < n; i++) out[(*count)++] = list[i].id;
    return RES_OK;
}

static Result profile_list(Result *context, uint8_t *out, const uint64_t *ids, int n) {
    if (!context || n < 0 || n > 300 || (n && (!out || !ids))) return RES_FAIL;
    *context = RES_FAIL;
    grid0_friend list[300];
    int total = read_friends(list);
    if (total < 0) return RES_FAIL;
    for (int i = 0; i < n; i++, out += 0x100) {
        memset(out, 0, 0x100);
        const grid0_friend *f = find_friend(list, total, ids[i]);
        if (f) {
            memcpy(out, &f->id, 8);
            memcpy(out + 8, f->nickname, 33);
            out[0xd0] = 1;
        }
    }
    *context = RES_OK;
    return RES_OK;
}

HLE_FORCE("_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileEPKNS_7account23NetworkServiceAccountIdEi", "returns local Grid0+ friend profiles", Result,
          h_fr_Profiles, Result *context, uint8_t *out, const uint64_t *ids, int n) {
    return profile_list(context, out, ids, n);
}

HLE_FORCE("_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendEPKNS_7account23NetworkServiceAccountIdEi", "returns local Grid0+ friend records", Result,
          h_fr_Records, uint8_t *out, const uint64_t *ids, int n) {
    if (n < 0 || n > 300 || (n && (!out || !ids))) return RES_FAIL;
    grid0_friend list[300];
    int total = read_friends(list);
    if (total < 0) return RES_FAIL;
    for (int i = 0; i < n; i++, out += 0x200) {
        const grid0_friend *f = find_friend(list, total, ids[i]);
        if (f) friend_record(out, f);
        else memset(out, 0, 0x200);
    }
    return RES_OK;
}

HLE_FORCE("_ZNK2nn7friends6Friend15GetProfileImageEPmPvm", "serves a cached Grid0+ friend picture", Result,
          h_fr_Image, const uint8_t *self, size_t *count, void *out, size_t capacity) {
    if (!self || !count) return RES_FAIL;
    *count = 0;
    const char *folder = getenv("DM_GRID0_IMAGES");
    if (!folder || !*folder || !self[0x128]) return RES_OK;
    uint64_t id;
    memcpy(&id, self + 0x10, sizeof id);
    char name[32];
    snprintf(name, sizeof name, "%016llx.jpg", (unsigned long long)id);
    int dir = open(folder, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (dir < 0) return RES_OK;
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    close(dir);
    if (fd < 0) return RES_OK;
    struct stat st;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 0x40000 &&
        (uint64_t)st.st_size <= capacity && out) {
        size_t at = 0, len = (size_t)st.st_size;
        while (at < len) {
            ssize_t n = read(fd, (char *)out + at, len - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            at += (size_t)n;
        }
        if (at == len) *count = len;
    }
    close(fd);
    return RES_OK;
}

HLE_FORCE("_ZN2nn7friends25EnsureFriendListAvailableEPNS0_12AsyncContextE", "completes when a Grid0+ friend snapshot exists", Result,
          h_fr_Ensure, Result *context) {
    if (!context) return RES_FAIL;
    grid0_friend list[300];
    *context = read_friends(list) < 0 ? RES_FAIL : RES_OK;
    return *context;
}

HLE_FORCE("_ZN2nn7friends25EnsureFriendListAvailableEPNS0_12AsyncContextERKNS_7account3UidE", "completes when a Grid0+ friend snapshot exists", Result,
          h_fr_EnsureUid, Result *context, const void *uid) {
    (void)uid;
    return h_fr_Ensure(context);
}

HLE_FORCE("_ZN2nn7friends12AsyncContext7HasDoneEPb", "local friend queries are completed before returning", Result,
          h_fr_AcDone, const Result *self, uint8_t *done) {
    if (!self || !done) return RES_FAIL;
    *done = 1;
    return RES_OK;
}


// Notification event that never fires (GetSystemEvent-style calls return a pointer; bound on the guest thread on first use)
static _Alignas(16) uint8_t g_ev_notify[0x100], g_ev_invite[0x100];
static void *quiet_event(uint8_t *ev) { hle_bind_system_event(ev, 0); return ev; }

HLE_FORCE("_ZN2nn7friends10InitializeEv", "connects to the friends service (cut)", void, h_fr_Initialize, void) {}
// AsyncContext: no request is sent; the completion event fires immediately and the result is failure (same as hle_account.c)
HLE_FORCE("_ZN2nn7friends12AsyncContextC1Ev", "async context creates no session (cut)", void, h_fr_AcCtor, Result *self) { *self = RES_FAIL; }
HLE_FORCE("_ZN2nn7friends12AsyncContextD1Ev", "async context has no session to close (cut)", void, h_fr_AcDtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7friends12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", "completion event fires immediately (cut)", Result, h_fr_AcGetEv, void *self, void *ev) { (void)self; hle_signal_system_event(ev); return RES_OK; }
HLE_FORCE("_ZNK2nn7friends12AsyncContext9GetResultEv", "result of the local friend query", Result, h_fr_AcResult, const Result *self) { return self ? *self : RES_FAIL; }
// Lists / profiles / play history
HLE_FORCE("_ZN2nn7friends13GetFriendListEPiPNS0_6FriendEiiRKNS0_12FriendFilterE", "friend list is empty (cut)", Result, h_fr_GetFriendList, int *count, void *out, int off, int n, const void *filt) {
    (void)out; (void)off; (void)n; (void)filt; if (count) *count = 0; return RES_FAIL;
}
// Blocked users, SDK 4's overload without a Uid: an empty list and success. Dark Souls Remastered asks after the opening movie and turns a failure into an error for the error applet
// (main+0x8ff9f0). The Uid overload below reports a failure, which DRAGON QUEST XI S takes as it is
HLE_FORCE("_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdEii", "blocked user list is empty (cut)", Result, h_fr_GetBlocked4, int *count, void *out, int off, int n) {
    (void)out; (void)off; (void)n; if (count) *count = 0; return RES_OK;
}
HLE_FORCE("_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileERKNS_7account3UidEPKNS5_23NetworkServiceAccountIdEi", "profile query fails (cut)",
          Result, h_fr_GetProfileList, Result *ctx, uint8_t *out, const void *uid, const uint64_t *ids, int n) { (void)uid; return profile_list(ctx, out, ids, n); }
HLE_FORCE("_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendERKNS_7account3UidEPKNS3_23NetworkServiceAccountIdEi", "friend info update fails (cut)",
          Result, h_fr_UpdateFriendInfo, uint8_t *f, const void *uid, const uint64_t *ids, int n) { (void)uid; return h_fr_Records(f, ids, n); }
HLE_FORCE("_ZN2nn7friends14AddPlayHistoryERKNS0_26PlayHistoryRegistrationKeyERKNS0_15InAppScreenNameES6_", "play history is not registered (cut)",
          Result, h_fr_AddPlayHistory, const void *k, const void *a, const void *b) { (void)k; (void)a; (void)b; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb", "play history key unavailable (cut)",
          Result, h_fr_GetPHKey, void *k, const void *uid, int local) { (void)k; (void)uid; (void)local; return RES_FAIL; }
// The form without a Uid (SDK 20; Super Nintendo Entertainment System – Nintendo Classics 6.0.0 asks first thing in nnMain, main+0xc608): the SDK's own opens the friends service and
// aborts with 0xe15 when it cannot; cut the same way as the Uid form
HLE_FORCE("_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyEb", "play history key unavailable (cut)",
          Result, h_fr_GetPHKeyNoUid, void *k, int local) { (void)k; (void)local; return RES_FAIL; }
// Notification queue
HLE_FORCE("_ZN2nn7friends17NotificationQueueC1Ev", "notification queue creates no session (cut)", void, h_fr_NqCtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7friends17NotificationQueueD1Ev", "notification queue has no session to close (cut)", void, h_fr_NqDtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7friends17NotificationQueue10InitializeERKNS_7account3UidE", "notification queue init fails (cut)", Result, h_fr_NqInit, void *self, const void *uid) { (void)self; (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends17NotificationQueue14GetSystemEventEv", "notification event never fires (cut)", void *, h_fr_NqGetEv, void *self) { (void)self; return quiet_event(g_ev_notify); }
HLE_FORCE("_ZN2nn7friends17NotificationQueue3PopEPNS0_16NotificationInfoE", "notification queue is always empty (cut)", Result, h_fr_NqPop, void *self, void *info) { (void)self; (void)info; return RES_FAIL; }
// Invitations
HLE_FORCE("_ZN2nn7friends36GetFriendInvitationNotificationEventEv", "invitation notification event never fires (cut)", void *, h_fr_InvEv, void) { return quiet_event(g_ev_invite); }
HLE_FORCE("_ZN2nn7friends38TryPopFriendInvitationNotificationInfoEPNS_7account3UidEPmPvm", "no invitations (cut)", int, h_fr_InvPop, void *uid, uint64_t *sz, void *buf, size_t n) {
    (void)uid; (void)sz; (void)buf; (void)n; return 0;
}
HLE_FORCE("_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", "invitations unavailable (cut)",
          Result, h_fr_StartInv, const void *uid, int n, const void *d, const void *p, size_t sz) { (void)uid; (void)n; (void)d; (void)p; (void)sz; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", "invitations unavailable (cut)",
          Result, h_fr_SendInv, const void *uid, const void *ids, int n, const void *d, const void *p, size_t sz) { (void)uid; (void)ids; (void)n; (void)d; (void)p; (void)sz; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends18ShowUserDetailInfoERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", "friend detail applet (cut)",
          Result, h_fr_ShowDetail, const void *uid, const void *id, const void *a, const void *b) { (void)uid; (void)id; (void)a; (void)b; return RES_FAIL; }
// Friend list applets (Engage's friends menu): the original starts an applet, the host has no applet proxy
HLE_FORCE("_ZN2nn7friends14ShowFriendListERKNS_7account3UidE", "friend list applet (cut)", Result, h_fr_ShowList, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends19ShowBlockedUserListERKNS_7account3UidE", "blocked user list applet (cut)", Result, h_fr_ShowBlocked, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends29ShowReceivedFriendRequestListERKNS_7account3UidE", "received friend request applet (cut)", Result, h_fr_ShowRecv, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends23StartFacedFriendRequestERKNS_7account3UidE", "in-person friend request applet (cut)", Result, h_fr_StartFaced, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends25StartSendingFriendRequestERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", "send friend request applet (cut)",
          Result, h_fr_StartSend, const void *uid, const void *nsa, const void *mine, const void *theirs) { (void)uid; (void)nsa; (void)mine; (void)theirs; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends33ShowMethodsOfSendingFriendRequestERKNS_7account3UidE", "send friend request applet (cut)", Result, h_fr_ShowSend, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEii", "blocked user list is empty (cut)",
          Result, h_fr_GetBlocked, int *count, void *out, const void *uid, int off, int n) { (void)out; (void)uid; (void)off; (void)n; if (count) *count = 0; return RES_FAIL; }
// Online play sessions (DRAGON QUEST XI S)
HLE_FORCE("_ZN2nn7friends28DeclareOpenOnlinePlaySessionERKNS_7account3UidE", "online play session unavailable (cut)", Result, h_fr_OpenSession, const void *uid) { (void)uid; return RES_FAIL; }
HLE_FORCE("_ZN2nn7friends29DeclareCloseOnlinePlaySessionERKNS_7account3UidE", "online play session unavailable (cut)", Result, h_fr_CloseSession, const void *uid) { (void)uid; return RES_FAIL; }
// A user's own presence succeeds offline. The host accepts initialization, description and commit without publishing to the friends service.
// Returning failure here can stop a game's startup; see services.md, "Friends presence is accepted offline".
HLE_FORCE("_ZN2nn7friends12UserPresence10InitializeERKNS_7account3UidE", "presence accepted, not published (cut)", Result, h_fr_UpInit, void *self, const void *uid) { (void)self; (void)uid; return RES_OK; }
HLE_FORCE("_ZN2nn7friends12UserPresence14SetDescriptionEPKc", "presence accepted, not published (cut)", Result, h_fr_UpDesc, void *self, const char *s) { (void)self; (void)s; return RES_OK; }
HLE_FORCE("_ZN2nn7friends12UserPresence6CommitEv", "presence accepted, not published (cut)", Result, h_fr_UpCommit, void *self) { (void)self; return RES_OK; }
