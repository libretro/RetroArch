package com.retroarch.playcore;

import com.retroarch.browser.retroactivity.RetroActivityCommon;

public class PlayCoreManager {

    private PlayCoreManager() {}

    private static PlayCoreManager instance;

    public static PlayCoreManager getInstance() {
        if (instance == null) {
            instance = new PlayCoreManager();
        }

        return instance;
    }

    public void onCreate(RetroActivityCommon newActivity) {}
    public void onDestroy() {}

    public boolean isModuleInstalled(String moduleName) {
        return false;
    }

    public void downloadCore(final String coreName, final int generation) {}
    public void deleteCore(String coreName) {}
}
