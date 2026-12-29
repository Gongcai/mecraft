#include "GameplayState.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "GameStateMachine.h"
#include "player/InputContextManager.h"
#include "CommandState.h"
#include "GameplayStateEcsBridge.h"
#include "SleepingState.h"
#include "../interaction/BlockInteractionDispatcher.h"
#include "../inventory/ContainerStateFactory.h"
#include "../inventory/CreativeInventoryState.h"
#include "../inventory/InventoryState.h"
#include "../modes/CreativeModeState.h"
#include "UIState.h"
#include "UIStateContext.h"
#include "../../ecs/GameplayRegistry.h"
#include "../../ecs/GameplayScene.h"
#include "../../ecs/components/Components.h"
#include "../../ecs/util/GameplayRuntimeContext.h"
#include "../../ecs/util/InputFrameState.h"
#include "../../client/GameClient.h"
#include "../../locale/LocaleManager.h"
#include "../../player/Inventory.h"
#include "../../ui/core/UIRenderer.h"
#include "../../world/World.h"
#include "../../world/WorldRaycast.h"
#include "../../world/block/BedBlock.h"
#include "../../world/block/BlockStateRegistry.h"

namespace {

constexpr float kBlockPickDistance = 6.0f;

[[noreturn]] void failGameplayState(const std::string& message) {
    std::cerr << message << '\n';
    std::abort();
}

} // namespace

GameplayState::GameplayState(StateDependencies deps, const IGameplayModeRules& modeRules,
                             const GameplayMode gameplayMode)
    : GameplayState(
          GameplayStateContext{deps.fsm, deps.context, deps.input, deps.uiRenderer, deps.ecsRegistry, deps.inventory,
                               deps.localeManager, deps.gameClient, deps.renderScene, &deps.world,
                               [&world = deps.world, &client = deps.gameClient](const int distance) {
                                   world.setRenderDistance(distance);
                                   client.clientWorld().setRenderDistance(distance);
                                   client.sendViewConfig(distance);
                               },
                               deps.isMultiplayer, deps.window, deps.presentationController},
          InventoryStateContext{deps.fsm, deps.inventory, deps.context, deps.input, deps.uiRenderer, deps.dropSystem,
                                deps.ecsRegistry, &deps.gameClient, deps.isMultiplayer},
          CommandStateContext{deps.fsm, deps.context, deps.input, deps.uiRenderer, deps.lastSubmittedCommand,
                              deps.world, deps.ecsRegistry, deps.localeManager, deps.gameClient, deps.isMultiplayer},
          [deps]() -> std::unique_ptr<IGameState> { return std::make_unique<CreativeModeState>(deps); },
          [deps]() -> std::unique_ptr<IGameState> { return std::make_unique<GameplayState>(deps); }, modeRules,
          gameplayMode) {}

GameplayState::GameplayState(GameplayStateContext gameplayCtx, InventoryStateContext inventoryCtx,
                             CommandStateContext commandCtx, StateFactory makeCreativeModeState,
                             StateFactory makeSurvivalModeState, const IGameplayModeRules& modeRules,
                             const GameplayMode gameplayMode)
    : m_ctx(gameplayCtx), m_inventoryCtx(inventoryCtx), m_commandCtx(commandCtx),
      m_makeCreativeModeState(std::move(makeCreativeModeState)),
      m_makeSurvivalModeState(std::move(makeSurvivalModeState)), m_modeRules(modeRules), m_gameplayMode(gameplayMode) {}

void GameplayState::onEnter() {
    if (m_ctx.context.getCurrentContext() != InputContextType::Gameplay) {
        m_ctx.context.switchContext(InputContextType::Gameplay);
    }
    m_ctx.input.captureMouse(true);
    m_ctx.uiRenderer.setInventoryPanelVisible(false);
    m_ctx.uiRenderer.setStoragePanelVisible(false);
    m_ctx.uiRenderer.setMachinePanelVisible(false);
    m_ctx.uiRenderer.setCreativeInventoryVisible(false);
    m_ctx.input.clearUIDragItem();

    if (!m_ctx.ecsRegistry.ctxHas<ecs::GameplayRuntimeContext>()) {
        m_ctx.ecsRegistry.ctxSet<ecs::GameplayRuntimeContext>();
    }
    auto& runtime = m_ctx.ecsRegistry.ctxGet<ecs::GameplayRuntimeContext>();
    runtime.modeRules = &m_modeRules;
    runtime.gameplayMode = m_gameplayMode;

    GameplayStateEcsBridge::syncSelectedHotbarSlot(m_ctx.ecsRegistry, m_ctx.inventory);
}

void GameplayState::update(float dt, const InputSnapshot& snapshot) {
    static_cast<void>(snapshot);
    if (handleBlockContainerInteraction(snapshot)) {
        if (m_ctx.ecsRegistry.ctxHas<ecs::InputFrameState>()) {
            m_ctx.ecsRegistry.ctxGet<ecs::InputFrameState>().blockInteractionConsumedUseItem = true;
        }
        resetBlockBreakSession();
        return;
    }
    if (handleInventoryTransition()) {
        resetBlockBreakSession();
        return;
    }
    if (handleCommandTransition()) {
        resetBlockBreakSession();
        return;
    }
    if (handleMenuTransition()) {
        resetBlockBreakSession();
        return;
    }

    driveLegacyGameplayBridge(dt);
}

bool GameplayState::handleBlockContainerInteraction(const InputSnapshot& snapshot) {
    static_cast<void>(snapshot);
    if (!m_ctx.context.isActionTriggered(Action::UseItemJustPressed)) {
        return false;
    }
    if (m_ctx.context.isActionHeld(Action::Crouch)) {
        return false;
    }

    if (m_ctx.world == nullptr) {
        failGameplayState("Block interaction requires an active world context");
    }

    auto view = m_ctx.ecsRegistry.view<ecs::LocalPlayerTag, ecs::TransformComponent, ecs::CameraStateComponent,
                                       ecs::BlockTargetComponent, ecs::BlockInteractionRuntimeComponent>();
    for (auto entity : view) {
        const auto& transform = view.get<ecs::TransformComponent>(entity);
        const auto& camera = view.get<ecs::CameraStateComponent>(entity);
        auto& target = view.get<ecs::BlockTargetComponent>(entity);
        auto& runtime = view.get<ecs::BlockInteractionRuntimeComponent>(entity);

        // Refresh the pick target from the latest camera orientation before deciding on interaction,
        // because the gameplay state update runs before the ECS fixed-update systems each tick.
        const PhysicsInfo pickRay = {transform.position + glm::vec3(0.0f, transform.eyeHeight, 0.0f), camera.front};
        const RayHit hit = raycastWorldView(*m_ctx.world, pickRay, kBlockPickDistance);
        target.hasTarget = hit.hit && hit.kind == RayHitKind::Block;
        target.targetState =
            target.hasTarget ? m_ctx.world->getBlockState(hit.blockPos.x, hit.blockPos.y, hit.blockPos.z)
                             : NULL_BLOCK_STATE;
        target.targetBlock = target.hasTarget ? hit.blockPos : glm::ivec3{};
        target.placeBlock = target.hasTarget ? hit.blockPos + hit.normal : glm::ivec3{};
        target.hitNormal = target.hasTarget ? hit.normal : glm::ivec3{};
        target.hitPosition = target.hasTarget ? hit.position : glm::vec3{};

        if (!target.hasTarget) {
            continue;
        }
        if (runtime.postPlaceInteractionSuppressSeconds > 0.0f && runtime.recentlyPlacedBlock == target.targetBlock) {
            continue;
        }

        const BlockStateId targetState = target.targetState;
        const BlockID targetBlock = BlockStateRegistry::getBlockId(targetState);
        if (game::interaction::hasBlockInteraction(targetBlock)) {
            if (m_ctx.isMultiplayer) {
                net::ClientBlockAction action;
                action.action = net::ClientBlockActionType::Interact;
                action.targetBlock = target.targetBlock;
                action.playerPosition = transform.position;
                m_ctx.gameClient.sendBlockAction(action);
            } else {
                game::interaction::applyBlockInteraction(*m_ctx.world, target.targetBlock);
            }
            runtime.placeCooldownRemaining =
                std::max(runtime.placeCooldownRemaining, m_modeRules.placeCooldownSeconds());
            return true;
        }

        if (BedBlockLogic::isBedState(targetState)) {
            runtime.placeCooldownRemaining =
                std::max(runtime.placeCooldownRemaining, m_modeRules.placeCooldownSeconds());
            if (m_ctx.isMultiplayer) {
                m_ctx.uiRenderer.appendWarningLine(m_ctx.localeManager.tr("sleep_singleplayer_only"));
                return true;
            }
            if (!m_ctx.world->getDayNightSystem().isNightTime()) {
                m_ctx.uiRenderer.appendWarningLine(m_ctx.localeManager.tr("sleep_night_only"));
                return true;
            }
            m_ctx.fsm.pushState(std::make_unique<SleepingState>(m_ctx.fsm, m_ctx.context, m_ctx.input, *m_ctx.world));
            return true;
        }

        const BlockDef& targetDef = BlockRegistry::getFast(targetBlock);
        if (!targetDef.containerUi.empty()) {
            m_ctx.fsm.pushState(
                ContainerStateFactory::create(m_inventoryCtx, targetDef.containerUi, target.targetBlock));
            return true;
        }
    }

    return false;
}

bool GameplayState::handleInventoryTransition() {
    if (!m_ctx.context.isActionTriggered(Action::Inventory)) {
        return false;
    }
    if (m_gameplayMode == GameplayMode::Creative) {
        m_ctx.fsm.pushState(std::make_unique<CreativeInventoryState>(m_inventoryCtx));
        return true;
    }
    m_ctx.fsm.pushState(std::make_unique<InventoryState>(m_inventoryCtx, m_gameplayMode));
    return true;
}

bool GameplayState::handleMenuTransition() {
    if (!m_ctx.context.isActionTriggered(Action::Menu)) {
        return false;
    }

    // G6: Create UIState with narrow UIStateContext
    UIStateContext uiCtx{
        m_ctx.fsm,
        m_ctx.context,
        m_ctx.input,
        m_ctx.uiRenderer,
        m_ctx.localeManager,
        m_ctx.renderScene,
        m_ctx.world,
        m_ctx.renderDistanceSetter,
        [ecsRegistry = &m_ctx.ecsRegistry](const app::ControlSettings& settings) {
            if (ecsRegistry != nullptr) {
                ecs::applyControlSettingsToRegistry(ecsRegistry->registry(), settings);
            }
        },
        m_ctx.window,
        m_ctx.presentationController};
    m_ctx.fsm.pushState(std::make_unique<UIState>(uiCtx));
    return true;
}

bool GameplayState::handleCommandTransition() {
    if (!m_ctx.context.isActionTriggered(Action::OpenCommand)) {
        return false;
    }

    m_ctx.fsm.pushState(std::make_unique<CommandState>(m_commandCtx, m_makeCreativeModeState, m_makeSurvivalModeState));
    return true;
}

void GameplayState::driveLegacyGameplayBridge(float dt) {
    static_cast<void>(dt);
}

void GameplayState::resetBlockBreakSession() {
    GameplayStateEcsBridge::resetBlockBreakSession(m_ctx.ecsRegistry);
}
