// The second screen's figures, read on the game thread from the same structures the pause menu's
// radar reads (SingleGameSection::setDispMemberSMenu, og::newScreen::ObjSMenuMap). Called by the
// patched SingleGameSection::doUpdate once per frame; nothing here allocates.
#include "platform/second_screen_status.hpp"

#include "Game/SingleGame.h"
#include "Game/SingleGameSection.h"
#include "Game/GameSystem.h"
#include "Game/TimeMgr.h"
#include "Game/gamePlayData.h"
#include "Game/gameStat.h"
#include "Game/Navi.h"
#include "Game/CameraMgr.h"
#include "Game/Cave/RandMapMgr.h"
#include "Game/Cave/RandMapUnit.h"
#include "Game/Cave/Node.h"
#include "Game/Cave/ObjectLayout.h"
#include "Iterator.h"
#include "Radar.h"
#include "og/newScreen/ogUtil.h"

#include <cmath>
#include <cstring>

namespace {
p2::second_screen::Status status;

std::uint64_t tag(const char* name) {
    std::uint64_t value = 0;
    for (; *name; ++name) value = value << 8 | std::uint8_t(*name);
    return value;
}
// og::Screen::maskTag(tag, 1, 3): variant 3 of a name is the one the map shows.
std::uint64_t map_variant(std::uint64_t message) { return message ? (message & ~std::uint64_t(0xff)) | '3' : 0; }

void captains() {
    Iterator<Game::Navi> navis(Game::naviMgr);
    CI_LOOP(navis) {
        Game::Navi* navi = *navis;
        const int index = navi->mNaviIndex;
        if (!navi->isAlive() || index < 0 || index > 1) continue;
        const Vector3f position = navi->getPosition();
        auto& captain = status.captains[index];
        captain.x = position.x;
        captain.z = position.z;
        captain.face = navi->getFaceDir();
        captain.present = 1;
    }
}

void icons() {
    if (!Radar::mgr) return;
    FOREACH_NODE(Radar::Point, Radar::mgr->mActiveRadarNodes.mChild, point) {
        const int type = point->mObjType;
        // Captains are drawn from their own state; treasures, upgrades and unentered caves stay
        // hidden as on the pause menu's map.
        if (type < 0 || type >= Radar::MAP_HOLE + 1 || type == Radar::MAP_OLIMAR || type == Radar::MAP_LOUIE_PRESIDENT ||
            (type >= Radar::MAP_TREASURE && type <= Radar::MAP_UNENTERED_CAVE) || !point->mObject)
            continue;
        auto& icon = status.icons[status.icon_count];
        const Vector3f position = point->mObject->getPosition();
        icon.x = position.x;
        icon.z = position.z;
        icon.type = std::uint32_t(type);
        if (type == Radar::MAP_INCOMPLETE_CAVE || type == Radar::MAP_COMPLETED_CAVE)
            icon.label = map_variant(og::newScreen::caveIDtoMsgID(point->mCaveID));
        if (++status.icon_count == p2::second_screen::max_icons) break;
    }
}

void units() {
    Game::Cave::RandMapMgr* map = Game::Cave::randMapMgr;
    if (!map || !map->mGenerator || !map->mGenerator->mVisitedMapNodes) return;
    for (Game::Cave::MapNode* node = static_cast<Game::Cave::MapNode*>(map->mGenerator->mVisitedMapNodes->mChild); node;
         node = static_cast<Game::Cave::MapNode*>(node->mNext)) {
        if (!node->mUnitInfo) continue;
        const char* name = node->getUnitName();
        if (!name) continue;
        auto& unit = status.units[status.unit_count];
        std::strncpy(unit.name, name, sizeof unit.name - 1);
        unit.x = std::int16_t(node->getNodeOffsetX());
        unit.y = std::int16_t(node->getNodeOffsetY());
        unit.width = std::int16_t(node->mUnitInfo->getUnitSizeX());
        unit.height = std::int16_t(node->mUnitInfo->getUnitSizeY());
        unit.rotation = std::uint32_t(node->mUnitInfo->getUnitRotation());
        if (++status.unit_count == p2::second_screen::max_units) break;
    }
}
}

void p2_second_screen_publish(Game::SingleGameSection* section) {
    using namespace Game;
    if (!p2::second_screen::wanted() || !section || !section->mCurrentState) return;
    const int state = section->mCurrentState->mId;
    if (state != SingleGame::SGS_Game && state != SingleGame::SGS_Cave) return;
    if (!gameSystem || !gameSystem->isFlag(GAMESYS_IsGameWorldActive) || !playData || !naviMgr || !gameSystem->mTimeMgr)
        return;

    std::memset(&status, 0, sizeof status);
    const bool cave = gameSystem->mIsInCave;
    status.in_cave = cave;
    status.course = section->mCurrentCourseInfo ? std::uint32_t(section->mCurrentCourseInfo->mCourseIndex) : 0;
    status.day = int(gameSystem->mTimeMgr->mDayCount) + 1;
    status.pokos = cave ? playData->mCavePokoCount : playData->mPokoCount;
    status.debt_paid = playData->mPokoCount >= DEBT_AMOUNT;

    static const int colours[5] = {Red, Yellow, Blue, White, Purple};
    for (int i = 0; i < 5; ++i)
        if (playData->hasContainer(colours[i])) status.unlocked |= 1u << i;
    status.onion[0] = playData->mPikiContainer.getColorSum(Red);
    status.onion[1] = playData->mPikiContainer.getColorSum(Yellow);
    status.onion[2] = playData->mPikiContainer.getColorSum(Blue);
    status.ship[0] = playData->mPikiContainer.getColorSum(White);
    status.ship[1] = playData->mPikiContainer.getColorSum(Purple);

    Navi* active = naviMgr->getActiveNavi();
    const int leader = active ? int(active->mNaviIndex) : NAVIID_Olimar;
    status.active = active ? std::uint32_t(leader) : 0xff;
    for (int i = 0; i < 5; ++i) status.leader[i] = GameStat::formationPikis.getCount(leader, colours[i]);
    status.free = int(GameStat::alivePikis) - int(GameStat::formationPikis) - int(GameStat::workPikis);

    if (cave) {
        status.title = map_variant(og::newScreen::caveIDtoMsgID(section->mCaveIndex));
    } else {
        static const char* const courses[] = {"8390_03", "8391_03", "8392_03", "8393_03"};
        if (status.course < 4) status.title = tag(courses[status.course]);
    }
    if (active && cameraMgr && cameraMgr->mCameraObjList && cameraMgr->mCameraObjList[leader]) {
        const Vector3f view = cameraMgr->mCameraObjList[leader]->getViewVector();
        status.angle = 180.0f * std::atan2(view.x, -view.z) / 3.14159265f;
    }
    captains();
    icons();
    if (cave) units();
    p2::second_screen::publish(status);
}
