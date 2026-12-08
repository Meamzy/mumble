#pragma once

#include "Plugin.h"

class ScreenShareBuiltin final : public Plugin {
public:
    ScreenShareBuiltin() : Plugin(path(), true) {}

    static QString path() { return QStringLiteral("mumble:screen-share"); }

protected:
    void resolveFunctionPointers() override {
        m_pluginFnc.init = &mumble_init;
        m_pluginFnc.shutdown = &mumble_shutdown;
        m_pluginFnc.getName = &mumble_getName;
        m_pluginFnc.getVersion = &mumble_getVersion;
        m_pluginFnc.getAPIVersion = &mumble_getAPIVersion;
        m_pluginFnc.registerAPIFunctions = &mumble_registerAPIFunctions;
        m_pluginFnc.releaseResource = &mumble_releaseResource;
        m_pluginFnc.onServerSynchronized = &mumble_onServerSynchronized;
        m_pluginFnc.onServerDisconnected = &mumble_onServerDisconnected;
        m_pluginFnc.onChannelEntered = &mumble_onChannelEntered;
        m_pluginFnc.onChannelExited = &mumble_onChannelExited;
        m_pluginFnc.onUserRemoved = &mumble_onUserRemoved;
        m_pluginFnc.onUserTalkingStateChanged = &mumble_onUserTalkingStateChanged;
        m_pluginFnc.onReceiveData = &mumble_onReceiveData;
    }
};
