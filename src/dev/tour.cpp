// P2_DEV=tour: docs/Development-switches.md.
#include "dev/dev_hooks.hpp"

#include "starlet/os/host_allocation.hpp"

#include "System.h"
#include "Game/CameraMgr.h"
#include "Game/GameSystem.h"
#include "Game/MapMgr.h"
#include "Game/MoviePlayer.h"
#include "Game/Navi.h"
#include "Game/PikiContainer.h"
#include "Game/PikiMgr.h"
#include "Game/SingleGame.h"
#include "Game/SingleGameSection.h"
#include "Game/gamePlayData.h"
#include "Game/gameStages.h"
#include "Game/generalEnemyMgr.h"
#include "JSystem/JStudio/stb.h"

#include <dirent.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace p2::dev {
namespace {

using Id = Game::EnemyTypeID;

constexpr double settle_seconds = 6, capture_seconds = 0.5, refill_seconds = 5;

struct Place {
    int course = 0, floor = 0;
    char cave[5] = {};
    std::string name;
};

std::vector<Place> parse_places() {
    std::vector<Place> places;
    for (const char* at = std::getenv("P2_DEV_TOUR"); at && *at;) {
        const char* end = std::strchr(at, ',');
        Place p;
        p.name = end ? std::string(at, end) : std::string(at);
        const int fields = std::sscanf(p.name.c_str(), "%d:%4[a-z0-9_]:%d", &p.course, p.cave, &p.floor);
        if ((fields == 1 || fields == 3) && p.course >= 0 && p.course <= 3) places.push_back(p);
        else std::printf("dev: tour skips \"%s\"\n", p.name.c_str());
        at = end ? end + 1 : nullptr;
    }
    return places;
}

double seconds_of(clockid_t clock) {
    timespec t{};
    clock_gettime(clock, &t);
    return double(t.tv_sec) + double(t.tv_nsec) / 1e9;
}

std::map<std::string, long> thread_ticks() {
    std::map<std::string, long> ticks;
    DIR* tasks = opendir("/proc/self/task");
    if (!tasks) return ticks;
    while (const dirent* entry = readdir(tasks)) {
        const std::string path = std::string("/proc/self/task/") + entry->d_name + "/stat";
        FILE* f = entry->d_name[0] == '.' ? nullptr : std::fopen(path.c_str(), "r");
        if (!f) continue;
        char line[512] = {};
        const std::size_t read = std::fread(line, 1, sizeof line - 1, f);
        std::fclose(f);
        char *open = std::strchr(line, '('), *close = read ? std::strrchr(line, ')') : nullptr;
        long user = 0, system = 0;
        if (!open || !close ||
            std::sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &user, &system) != 2)
            continue;
        ticks[std::string(open + 1, close)] += user + system;
    }
    closedir(tasks);
    return ticks;
}

bool is_boss(int id) {
    switch (id) {
    case Id::EnemyID_Queen:
    case Id::EnemyID_SnakeCrow:
    case Id::EnemyID_OoPanModoki:
    case Id::EnemyID_KingChappy:
    case Id::EnemyID_Damagumo:
    case Id::EnemyID_Houdai:
    case Id::EnemyID_BigFoot:
    case Id::EnemyID_SnakeWhole:
    case Id::EnemyID_UmiMushi:
    case Id::EnemyID_UmiMushiBlind:
    case Id::EnemyID_BigTreasure:
    case Id::EnemyID_DangoMushi:
    case Id::EnemyID_BlackMan: return true;
    }
    return false;
}

bool is_creature(int id) {
    if (id >= Id::EnemyID_Tanpopo && id <= Id::EnemyID_Wakame_l) return false;
    if (id >= Id::EnemyID_BluePom && id <= Id::EnemyID_RandPom) return false;
    if (id >= Id::EnemyID_Rock && id <= Id::EnemyID_ElecHiba) return false;
    if (id >= Id::EnemyID_DaiodoRed && id <= Id::EnemyID_KareOoinu_l) return false;
    switch (id) {
    case Id::EnemyID_NULL:
    case Id::EnemyID_Pelplant:
    case Id::EnemyID_Bomb:
    case Id::EnemyID_Egg:
    case Id::EnemyID_PanModokiNest:
    case Id::EnemyID_JigumoNest:
    case Id::EnemyID_Stone:
    case Id::EnemyID_ShijimiChou:
    case Id::EnemyID_Tukushi:
    case Id::EnemyID_Watage:
    case Id::EnemyID_Pom:
    case Id::EnemyID_PanHouse: return false;
    }
    return true;
}

// Puts the leader beside the boss, or beside the creature with the most others around it.
void go_to_enemies(Game::Navi* navi) {
    struct Seen {
        Vector3f at;
        int id;
    };
    std::vector<Seen> seen;
    if (Game::generalEnemyMgr) {
        GeneralMgrIterator<Game::EnemyBase> all(Game::generalEnemyMgr);
        CI_LOOP(all) {
            Game::EnemyBase* enemy = all.getObject();
            if (enemy->isAlive() && is_creature(enemy->getEnemyTypeID()))
                seen.push_back({enemy->getPosition(), enemy->getEnemyTypeID()});
        }
    }
    const Seen* best = nullptr;
    int best_near = 0;
    for (const Seen& s : seen) {
        int near = is_boss(s.id) ? 1000 : 0;
        for (const Seen& other : seen) near += (other.at - s.at).length() < 400.0f;
        if (near > best_near) {
            best_near = near;
            best = &s;
        }
    }
    if (!best || !Game::mapMgr) {
        std::printf("dev: tour sees no creatures\n");
        return;
    }
    const float distance = is_boss(best->id) ? 220.0f : 150.0f;
    Vector3f at = best->at;
    float angle = 0;
    for (int i = 0; i < 8; ++i) {
        const float a = float(i) * 0.785398f;
        Vector3f candidate(best->at.x + distance * std::sin(a), best->at.y, best->at.z + distance * std::cos(a));
        candidate.y = Game::mapMgr->getMinY(candidate);
        if (std::fabs(candidate.y - best->at.y) > 40.0f) continue;
        at = candidate;
        angle = a + 3.14159265f;
        break;
    }
    navi->setPosition(at, false);
    navi->mFaceDir = angle;
    if (Game::cameraMgr) Game::cameraMgr->setCameraAngle(std::fmod(angle + 3.14159265f, 6.2831853f), 2);
    std::printf("dev: tour sees %zu creatures, goes to type %d with %d within 400\n", seen.size(), best->id,
                best_near % 1000);
}

struct Tour {
    std::vector<Place> places = parse_places();
    std::size_t at = 0;
    double seconds = std::getenv("P2_DEV_TOUR_SECONDS") ? std::atof(std::getenv("P2_DEV_TOUR_SECONDS")) : 20;
    double arrived = 0, started = 0, cpu = 0, last = 0, longest = 0, refill = 0, ended = 0;
    unsigned frames = 0, late = 0;
    std::map<std::string, long> ticks;
};

void measure(Tour& t, double now) {
    if (t.started == 0) {
        t.started = t.last = now;
        t.cpu = seconds_of(CLOCK_THREAD_CPUTIME_ID);
        t.longest = 0;
        t.frames = t.late = 0;
        t.ticks = thread_ticks();
        return;
    }
    ++t.frames;
    const double interval = now - t.last;
    t.last = now;
    t.longest = std::max(t.longest, interval);
    t.late += interval > 0.042;
    if (now - t.started < t.seconds) return;
    const double span = now - t.started, cpu = seconds_of(CLOCK_THREAD_CPUTIME_ID) - t.cpu;
    int pikis = 0;
    Iterator<Game::Piki> all(Game::pikiMgr);
    CI_LOOP(all) pikis += (*all)->isAlive();
    std::printf(
        "dev: tour place %s from %.3f to %.3f frames %u fps %.2f late %u longest %.0f ms game %.2f ms pikmin %d threads",
        t.places[t.at].name.c_str(), t.started, now, t.frames, t.frames / span, t.late, t.longest * 1e3,
        cpu * 1e3 / t.frames, pikis);
    for (const auto& [name, value] : thread_ticks()) {
        const double ms = double(value - t.ticks[name]) * 1e3 / double(sysconf(_SC_CLK_TCK)) / t.frames;
        if (ms >= 0.2) std::printf(" %s=%.1f", name.c_str(), ms);
    }
    std::printf("\n");
    std::fflush(stdout);
    t.ended = now;
    request_capture(("tour-" + std::to_string(t.at)).c_str());
}

bool leave(Tour& t, Game::SingleGameSection* game) {
    if (++t.at >= t.places.size()) {
        std::printf("dev: tour done\n");
        std::fflush(stdout);
        return false;
    }
    const Place& p = t.places[t.at];
    Game::CourseInfo* info = Game::stageList->getCourseInfo(p.course);
    game->mCurrentCourseInfo = info;
    Game::playData->setCurrentCourse(p.course);
    Game::playData->mCaveSaveData.mCavePikis.clear();
    t.arrived = t.started = t.ended = 0;
    if (p.cave[0]) {
        ID32 id((u32)p.cave[0] << 24 | (u32)p.cave[1] << 16 | (u32)p.cave[2] << 8 | (u32)p.cave[3]);
        for (int color = Game::Blue; color <= Game::Yellow; ++color)
            Game::playData->mCaveSaveData.mCavePikis.getCount(color, Game::Flower) = 30;
        Game::playData->mCaveSaveData.mDayTime = 0.25f;
        game->mCurrentFloor = p.floor;
        game->mCaveIndex = id.getID();
        game->mInCave = true;
        game->mCaveID = id;
        std::strcpy(game->mCaveFilename, info->getCaveinfoFilename_FromID(id));
    } else {
        game->mInCave = false;
    }
    return true;
}

std::atomic<const char*> capture{nullptr};
char capture_name[32];

}

void request_capture(const char* name) {
    if (capture.load()) return;
    std::snprintf(capture_name, sizeof capture_name, "%s", name);
    capture.store(capture_name);
}

const char* capture_requested() { return capture.exchange(nullptr); }

void tour() {
    static Tour* t = nullptr;
    Game::SingleGameSection* game = nullptr;
    {
        starlet::os::host_allocation_scope host;
        if (!t) t = new Tour;
        if (t->at >= t->places.size() || !Game::gameSystem || !Game::gameSystem->isStoryMode() || !Game::moviePlayer)
            return;
        game = static_cast<Game::SingleGameSection*>(Game::gameSystem->mSection);
        if (!game || !game->mCurrentState ||
            (game->mCurrentState->mId != Game::SingleGame::SGS_Game &&
             game->mCurrentState->mId != Game::SingleGame::SGS_Cave))
            return;
        Game::playData->mDemoFlags.all_one();
        Game::MoviePlayer* movie = Game::moviePlayer;
        if (movie->mDemoState == Game::DEMOSTATE_Playing && movie->isFlag(Game::MVP_DoSkip) && movie->mStudioControl &&
            !movie->mStudioControl->mSuspend && movie->mCurrentConfig && !movie->mCurrentConfig->isNeverSkippable()) {
            movie->skip();
            return;
        }
        if (!in_play()) return;
        const double now = seconds_of(CLOCK_MONOTONIC);
        Game::Navi* navi = leader();
        navi->setLifeMax();
        if (t->arrived == 0) {
            t->arrived = t->refill = now;
            std::printf("dev: tour at %s\n", t->places[t->at].name.c_str());
            go_to_enemies(navi);
            call_squad(true);
            std::fflush(stdout);
            return;
        }
        if (now - t->refill >= refill_seconds) {
            t->refill = now;
            call_squad(false);
        }
        if (now - t->arrived < settle_seconds) return;
        if (t->ended == 0) {
            measure(*t, now);
            return;
        }
        if (now - t->ended < capture_seconds || !leave(*t, game)) return;
    }
    const bool cave = game->mInCave;
    if (cave) game->loadMainMapSituation();
    Game::SingleGame::LoadArg arg(Game::SingleGame::MapEnter_NewDay, cave, false, false);
    game->mFsm->transit(game, Game::SingleGame::SGS_Load, &arg);
}

}
