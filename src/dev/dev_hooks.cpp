// Probe builds only (CMake P2_DEV_TOOLS; the package script refuses such builds).
// P2_DEV=action,... changes the game's state through its own structures, on the game
// thread, from PADRead:
//   challenge  Challenge Mode playable and every course open. Options > Save Settings
//              then writes it to the card with the game's own save.
//   sunset     Day 1 counts as day 2 with the Red Onion found, so the pause menu offers
//              Go to Sunset.
//   report     prints the play data a save carries whenever it changes, and each movie's name
//              when it starts.
//   story:C[:CAVE:FLOOR]  the file select enters course C (1 Awakening Wood, 2 Perplexing Pool,
//              3 Wistful Wild) on a new day, or resumes cave CAVE (f_02, y_01, l_03...) at
//              FLOOR (0-based) with 30 Pikmin of each onion colour, after the game's own test
//              setup (all courses and Pikmin types), with Purple and White Pikmin in the ship;
//              story:ending lands in Awakening Wood with the debt's Pokos, so the repay demo
//              enters the ending (movie, staff roll, results); story:map opens the world map with
//              every area open; see the patch to singleGS_FileSelect.cpp.
//   visit      every 20 s of play (game time outside cutscenes) moves the leader next to the
//              next of: the Titan Dweevil, each White or Purple Candypop Bud, the nearest
//              treasure (none beside the Titan, which carries its own), so their discovery
//              movies trigger; 15 s after the treasure it is
//              handed to the pod or ship as a carried treasure is (InteractSuck), which plays
//              the collection movie.
//   squad      three seconds into play, gather every Pikmin on the field around the leader,
//              filled up to 100, 20 of each colour in flower, and call them.
#include "dev/dev_hooks.hpp"

#include "starlet/os/host_allocation.hpp"

#include "System.h"
#include "Game/Data.h"
#include "Game/GameSystem.h"
#include "Game/PikiContainer.h"
#include "Game/PikiMgr.h"
#include "Game/TimeMgr.h"
#include "Game/Piki.h"
#include "Game/gamePlayData.h"
#include "DvdThreadCommand.h"
#include "Game/Interaction.h"
#include "Game/MapMgr.h"
#include "Game/MoviePlayer.h"
#include "Game/Navi.h"
#include "Game/EnemyIterator.h"
#include "Game/generalEnemyMgr.h"
#include "Game/pelletMgr.h"
#include "Game/Entities/ItemOnyon.h"
#include "Game/Entities/Pom.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// Called by the patched file select (probe builds) once a file starts.
extern "C" bool p2_dev_story(int* course, char* cave, int* floor) {
    const char* list = std::getenv("P2_DEV");
    if (!list) return false;
    const char* at = std::strstr(list, "story:");
    if (!at) return false;
    at += 6;
    if (!std::strncmp(at, "ending", 6)) {
        *course = -1;
        *floor = 0;
        cave[0] = 0;
        std::printf("dev: story start with the debt repaid\n");
        std::fflush(stdout);
        return true;
    }
    if (!std::strncmp(at, "map", 3)) {
        *course = -2;
        *floor = 0;
        cave[0] = 0;
        std::printf("dev: story start on the world map\n");
        std::fflush(stdout);
        return true;
    }
    char cave_name[8] = {};
    int c = 0, f = 0;
    const int fields = std::sscanf(at, "%d:%4[a-z0-9_]:%d", &c, cave_name, &f);
    if (fields < 1) return false;
    *course = c;
    *floor = fields == 3 ? f : 0;
    std::memcpy(cave, cave_name, fields == 3 ? 5 : 1);
    std::printf("dev: story start in course %d%s%s floor %d\n", c, fields == 3 ? " cave " : "", fields == 3 ? cave_name : "", *floor);
    std::fflush(stdout);
    return true;
}

namespace p2::dev {
namespace {

struct Actions {
    bool challenge = false, sunset = false, report = false, visit = false, squad = false;
};

Actions parse() {
    Actions a;
    const char* list = std::getenv("P2_DEV");
    if (!list) return a;
    const std::string s = std::string(",") + list + ",";
    a.challenge = s.find(",challenge,") != std::string::npos;
    a.sunset = s.find(",sunset,") != std::string::npos;
    a.report = s.find(",report,") != std::string::npos;
    a.visit = s.find(",visit,") != std::string::npos;
    a.squad = s.find(",squad,") != std::string::npos;
    return a;
}

void open_challenge(bool& announced) {
    if (!sys || !sys->mPlayData) return;
    Game::PlayCommonData& common = *sys->getCommonDataMgr();
    if (!common.mChallengeData.mCourses) return;
    common.mChallengeData.mGlobalFlags.set(Game::PlayChallengeGameData::PCGDF_IsPlayable);
    const int courses = common.challenge_get_coursenum();
    for (int i = 0; i < courses; ++i)
        if (!common.challenge_checkOpen(i)) common.challenge_setOpen(i);
    if (!announced) {
        std::printf("dev: Challenge Mode playable, %d courses open\n", courses);
        announced = true;
    }
}

void day_two(bool& announced) {
    if (!Game::gameSystem || !Game::gameSystem->mTimeMgr || !Game::playData || Game::gameSystem->mTimeMgr->mDayCount != 0) return;
    Game::gameSystem->mTimeMgr->mDayCount = 1;
    // Every real day 2 follows the Red Onion's discovery; the day-end results list one
    // counter pair per discovered colour and expect at least one. Pellet Posies cycle through
    // met colours only and spin forever when none is met.
    Game::playData->setContainer(Game::Red);
    Game::playData->setMeetPikmin(Game::Red);
    if (!announced) {
        std::printf("dev: day 1 counts as day 2 with the Red Onion found (Go to Sunset allowed)\n");
        announced = true;
    }
}

void report(std::string& last) {
    if (!Game::playData) return;
    Game::PlayData& p = *Game::playData;
    char line[192];
    const unsigned day = Game::gameSystem && Game::gameSystem->mTimeMgr ? Game::gameSystem->mTimeMgr->mDayCount : 0u;
    std::snprintf(line, sizeof line, "dev: play day %u pokos %d onion pikmin R%d Y%d B%d P%d W%d onions %02x story %02x minutes %d", day,
                  p.getPokoCount(), p.mPikiContainer.getColorSum(Game::Red), p.mPikiContainer.getColorSum(Game::Yellow),
                  p.mPikiContainer.getColorSum(Game::Blue), p.mPikiContainer.getColorSum(Game::Purple),
                  p.mPikiContainer.getColorSum(Game::White), unsigned(p.mHasContainerFlags), unsigned(p.mStoryFlags.typeView),
                  p.calcPlayMinutes());
    if (last != line) {
        last = line;
        std::printf("%s\n", line);
        std::fflush(stdout);
    }
}

// The movie player's state, its DVD command's mode and the DVD thread's queued commands,
// whenever one changes.
void report_movie_state() {
    static int last_state = -1, last_mode = -1, last_queue = -1;
    Game::MoviePlayer* player = Game::gameSystem ? Game::moviePlayer : nullptr;
    if (!player || !sys || !sys->mDvdThread) return;
    const int state = player->mDemoState, mode = player->mThreadCommand.mMode;
    const int queue = int(sys->mDvdThread->mCommandList.getNumLinks());
    if (state == last_state && mode == last_mode && queue == last_queue) return;
    last_state = state; last_mode = mode; last_queue = queue;
    std::printf("dev: movie state %d, its DVD command %d, DVD queue %d\n", state, mode, queue);
    std::fflush(stdout);
}

// Names each in-engine movie (cutscene) when it starts; one can follow another without an idle frame.
void report_movie(const Game::MovieConfig*& playing) {
    Game::MoviePlayer* player = Game::gameSystem ? Game::moviePlayer : nullptr;
    const Game::MovieConfig* now =
        player && player->mDemoState != Game::DEMOSTATE_Inactive ? player->mCurrentConfig : nullptr;
    if (now && now != playing) {
        std::printf("dev: movie %.32s\n", now->mMovieNameBuffer2);
        std::fflush(stdout);
    }
    playing = now;
}

struct Target {
    Vector3f at;
    const char* what;
};

// Times are game seconds of play (sys->mDeltaTime summed outside cutscenes).
struct Visit {
    float seconds = 0.0f, next_at = 10.0f, suck_at = -1.0f;
    bool found = false, boss = false;
    std::size_t next = 0;
    std::vector<Target> targets;
    Game::Pellet* treasure = nullptr;
};

// The title's NaviMgr has no array yet, so getAt and getActiveNavi return bad pointers there.
Game::Navi* leader() {
    if (!Game::naviMgr || !Game::naviMgr->mArray || Game::naviMgr->mMax <= NAVIID_Louie) return nullptr;
    for (int id : {NAVIID_Olimar, NAVIID_Louie})
        if (!Game::naviMgr->mOpenIds[id] && Game::naviMgr->mArray[id].mController1) return &Game::naviMgr->mArray[id];
    return nullptr;
}

// Menus (the ship's and Onions' Pikmin menus, the pause menu, cave prompts) freeze the game
// and pause movies until they close; moving the leader then would start a movie the menu
// never lets play.
bool in_play() {
    return Game::gameSystem && Game::gameSystem->isStoryMode() && !Game::gameSystem->mIsMoviePause &&
           !Game::gameSystem->mIsFrozen && Game::moviePlayer && Game::moviePlayer->mDemoState == Game::DEMOSTATE_Inactive &&
           leader();
}

void find_targets(Visit& v) {
    const Vector3f from = leader()->getPosition();
    if (Game::generalEnemyMgr) {
        int counts[Game::EnemyTypeID::EnemyID_COUNT] = {};
        GeneralMgrIterator<Game::EnemyBase> all(Game::generalEnemyMgr);
        CI_LOOP(all) {
            const int id = all.getObject()->getEnemyTypeID();
            if (id >= 0 && id < Game::EnemyTypeID::EnemyID_COUNT) ++counts[id];
        }
        std::string line = "dev: visit sees enemies (type id x count):";
        for (int id = 0; id < Game::EnemyTypeID::EnemyID_COUNT; ++id)
            if (counts[id]) line += " " + std::to_string(id) + "x" + std::to_string(counts[id]);
        std::printf("%s; candypop manager %s\n", line.c_str(), Game::generalEnemyMgr->getEnemyMgr(Game::EnemyTypeID::EnemyID_Pom) ? "present" : "absent");
        if (Game::EnemyMgrBase* boss = Game::generalEnemyMgr->getEnemyMgr(Game::EnemyTypeID::EnemyID_BigTreasure)) {
            Game::EnemyIterator<Game::EnemyBase> it(boss);
            CI_LOOP(it) v.targets.push_back({(*it)->getPosition(), "Titan Dweevil"});
            // The Titan carries its treasures: arriving next to it would play the first-treasure
            // movie, and a movie already playing drops the Titan's wake-up movie.
            if (!v.targets.empty()) {
                Game::playData->setDemoFlag(Game::DEMO_Discover_Treasure);
                v.boss = true;
            }
        }
        if (Game::EnemyMgrBase* poms = Game::generalEnemyMgr->getEnemyMgr(Game::EnemyTypeID::EnemyID_Pom)) {
            Game::EnemyIterator<Game::Pom::Obj> it(static_cast<Game::Pom::Mgr*>(poms));
            CI_LOOP(it) {
                const int kind = (*it)->getPikiKind();
                std::printf("dev: visit sees a Candypop Bud of Pikmin kind %d\n", kind);
                if (kind == Game::White || kind == Game::Purple)
                    v.targets.push_back({(*it)->getPosition(), kind == Game::White ? "White Candypop Bud" : "Purple Candypop Bud"});
            }
        }
    }
    if (Game::pelletMgr && !v.boss) {
        float best = 0.0f;
        Game::PelletIterator it;
        CI_LOOP(it) {
            Game::Pellet* pellet = *it;
            if (pellet->getKind() != PelletType::Treasure || !pellet->isAlive()) continue;
            const float d = (pellet->getPosition() - from).length();
            if (!v.treasure || d < best) {
                v.treasure = pellet;
                best = d;
            }
        }
        if (v.treasure) v.targets.push_back({v.treasure->getPosition(), "treasure"});
    }
    std::printf("dev: visit found %zu targets\n", v.targets.size());
    std::fflush(stdout);
}

void move_leader(const Target& t) {
    Vector3f at(t.at.x + 120.0f, t.at.y, t.at.z);
    if (Game::mapMgr) at.y = Game::mapMgr->getMinY(at);
    leader()->setPosition(at, false);
    std::printf("dev: visit %s at %.0f %.0f %.0f\n", t.what, at.x, at.y, at.z);
    std::fflush(stdout);
}

void visit(Visit& v) {
    if (!in_play() || !sys) return;
    v.seconds += sys->mDeltaTime;
    if (v.seconds < v.next_at) {
        if (v.suck_at < 0.0f || v.seconds < v.suck_at) return;
    } else if (!v.found) {
        v.found = true;
        find_targets(v);
        v.next_at = v.seconds + 20.0f;
    } else if (v.next < v.targets.size()) {
        move_leader(v.targets[v.next++]);
        v.next_at = v.seconds + 20.0f;
        if (v.next == v.targets.size() && v.treasure) v.suck_at = v.seconds + 15.0f;
    }
    if (v.suck_at >= 0.0f && v.seconds >= v.suck_at) {
        v.suck_at = -1.0f;
        Game::Onyon* goal = Game::ItemOnyon::mgr ? (Game::ItemOnyon::mgr->mPod ? Game::ItemOnyon::mgr->mPod : Game::ItemOnyon::mgr->mUfo) : nullptr;
        if (goal && v.treasure->isAlive()) {
            Game::InteractSuck suck(goal);
            v.treasure->stimulate(suck);
            std::printf("dev: visit hands the treasure to the %s\n", goal == Game::ItemOnyon::mgr->mPod ? "pod" : "ship");
            std::fflush(stdout);
        }
    }
}

void squad(float& seconds) {
    if (seconds < 0.0f || !in_play() || !Game::pikiMgr) return;
    seconds += sys->mDeltaTime;
    if (seconds < 3.0f) return;
    seconds = -1.0f;
    Game::Navi* navi = leader();
    const Vector3f from = navi->getPosition();
    std::vector<Game::Piki*> pikis;
    Iterator<Game::Piki> all(Game::pikiMgr);
    CI_LOOP(all) if ((*all)->isAlive()) pikis.push_back(*all);
    const std::size_t found = pikis.size();
    while (pikis.size() < 100) {
        Game::Piki* piki = Game::pikiMgr->birth();
        if (!piki) break;
        piki->init(nullptr);
        pikis.push_back(piki);
    }
    for (std::size_t i = 0; i < pikis.size(); ++i) {
        const float angle = 0.5f * float(i), distance = 20.0f + 0.8f * float(i);
        Vector3f at(from.x + distance * std::sin(angle), from.y, from.z + distance * std::cos(angle));
        if (Game::mapMgr) at.y = Game::mapMgr->getMinY(at);
        pikis[i]->setPosition(at, false);
        pikis[i]->changeShape(int(i % 5));
        pikis[i]->changeHappa(Game::Flower);
        Game::InteractFue call(navi, false, true);
        pikis[i]->stimulate(call);
    }
    std::printf("dev: squad of %zu at %.0f %.0f %.0f, %zu of them already on the field\n", pikis.size(), from.x, from.y, from.z, found);
    std::fflush(stdout);
}
}

void on_pad_read() {
    // PADRead runs on a guest thread, whose allocations come from the game's current
    // JKRHeap; these strings outlive that heap.
    starlet::os::host_allocation_scope host;
    static const Actions actions = parse();
    static bool challenge_announced = false, sunset_announced = false;
    static std::string last_report;
    static Visit visits;
    static const Game::MovieConfig* movie_playing = nullptr;
    if (actions.challenge) open_challenge(challenge_announced);
    if (actions.sunset) day_two(sunset_announced);
    if (actions.report) {
        report(last_report);
        report_movie(movie_playing);
        report_movie_state();
    }
    if (actions.visit) visit(visits);
    static float squad_seconds = 0.0f;
    if (actions.squad) squad(squad_seconds);
}

}
