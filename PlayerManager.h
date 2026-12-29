#pragma once

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <Windows.h>
#include "PlayerInstance.h"

class CPlayerManager
{
public:
    static CPlayerManager& Instance()
    {
        static CPlayerManager instance;
        return instance;
    }

    HRESULT CreatePlayer(HWND parentWnd, long* playerInstance)
    {
        if (!parentWnd || !IsWindow(parentWnd) || !playerInstance)
            return E_INVALIDARG;

        CPlayerGlobalContext& context = CPlayerGlobalContext::GetInstance();
        if (!context.IsInitialized())
        {
            HRESULT hr = context.Initialize();
            if (FAILED(hr))
                return hr;
        }

        std::shared_ptr<CPlayerInstance> player = std::make_shared<CPlayerInstance>();
        HRESULT hr = player->Initialize(parentWnd);
        if (FAILED(hr))
            return hr;

        const long instance = m_nextPlayerId.fetch_add(1);

        {
            std::unique_lock<std::shared_mutex> lock(m_mutex);
            m_players.emplace(instance, std::move(player));
        }

        *playerInstance = instance;

        return S_OK;
    }

    HRESULT ReleasePlayer(long playerInstance)
    {
        std::unique_lock<std::shared_mutex> lock(m_mutex);

        auto it = m_players.find(playerInstance);
        if (it == m_players.end())
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        m_players.erase(it);

        return S_OK;
    }

    HRESULT SetPlayerWindowPos(long playerInstance, RECT newWindowPos)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->SetWindowPos(newWindowPos);
    }

    HRESULT GetPlayerWindowPos(long playerInstance, RECT* windowPos)
    {
        if (!windowPos)
            return E_INVALIDARG;

        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->GetWindowPos(windowPos);
    }

    HRESULT SetPlaybackSpeed(long playerInstance, long playSpeed)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->SetPlaybackSpeed(playSpeed);
    }

    HRESULT PlayLive(long playerInstance, long cameraNumber, long playSpeed)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->PlayLive(cameraNumber, playSpeed);
    }

    HRESULT PlayStop(long playerInstance)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->PlayStop();
    }

    HRESULT PlayPause(long playerInstance)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->PlayPause();
    }

    HRESULT PlayResume(long playerInstance)
    {
        std::shared_ptr<CPlayerInstance> player = GetPlayer(playerInstance);
        if (!player)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        return player->PlayResume();
    }

private:
    CPlayerManager() = default;
    ~CPlayerManager() = default;

    CPlayerManager(const CPlayerManager&) = delete;
    CPlayerManager(CPlayerManager&&) = delete;
    CPlayerManager& operator=(const CPlayerManager&) = delete;
    CPlayerManager& operator=(CPlayerManager&&) = delete;

    std::shared_ptr<CPlayerInstance> GetPlayer(long playerInstance) const
    {
        std::shared_lock<std::shared_mutex> lock(m_mutex);

        auto it = m_players.find(playerInstance);
        if (it == m_players.end())
            return nullptr;

        return it->second;
    }

private:
    mutable std::shared_mutex m_mutex;
    std::unordered_map<long, std::shared_ptr<CPlayerInstance>> m_players;
    std::atomic<long> m_nextPlayerId{ 1 };
};