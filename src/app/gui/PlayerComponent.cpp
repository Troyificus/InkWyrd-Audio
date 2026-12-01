#include "PlayerComponent.h"

#include "InkwyrdLookAndFeel.h"

#include <iterator>

#include "InkwyrdTheme.h"
#include "TrackName.h"

namespace
{
    constexpr int kMargin = 16;
}

PlayerComponent::PlayerComponent(PlaylistEngine& playlistToUse,
                                  MasterEngine& masterEngineToUse,
                                  const TrackMetadataStore& trackMetadataToUse,
                                  std::function<void()> onTogglePlaylistToUse,
                                  std::function<void()> onToggleLibraryToUse,
                                  std::function<void()> onToggleVoiceFxToUse,
                                  std::function<void()> onToggleSoundboardToUse,
                                  std::function<void()> onToggleScenesToUse,
                                  std::function<void()> onSettingsClickedToUse)
    : playlist(playlistToUse),
      masterEngine(masterEngineToUse),
      trackMetadata(trackMetadataToUse),
      onTogglePlaylist(std::move(onTogglePlaylistToUse)),
      onToggleLibrary(std::move(onToggleLibraryToUse)),
      onToggleVoiceFx(std::move(onToggleVoiceFxToUse)),
      onToggleSoundboard(std::move(onToggleSoundboardToUse)),
      onToggleScenes(std::move(onToggleScenesToUse))
{
    nowPlaying = std::make_unique<NowPlayingDisplay>(playlist, masterEngine.getSpectrumTap(), trackMetadata);
    addAndMakeVisible(*nowPlaying);

    discordStatusLabel.setText("Local monitor only - no Discord credentials configured.", juce::dontSendNotification);
    addAndMakeVisible(discordStatusLabel);

    warningBannerLabel.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
    addAndMakeVisible(warningBannerLabel);

    // Hidden until the update check actually finds something.
    addChildComponent(updateLink);

    monitorHintLabel.setFont(juce::Font(juce::FontOptions(13.0f)));
    addAndMakeVisible(monitorHintLabel);

    updatePlayButtonText();
    addAndMakeVisible(playButton);
    playButton.onClick = [this]
    {
        // Pause, not stop: this one keeps your place.
        if (playlist.isPlaying() && !playlist.isFadingOut())
            playlist.pause();
        else
            playlist.resume();

        updatePlayButtonText();
    };

    addAndMakeVisible(stopButton);
    stopButton.onClick = [this]
    {
        playlist.hardStop();
        refreshToggleStates();
    };

    addAndMakeVisible(fadeOutButton);
    fadeOutButton.onClick = [this]
    {
        playlist.fadeOutAndStop(fadeOutSlider.getValue());
        refreshToggleStates();
    };

    updateCrossfadeToggleText();
    addAndMakeVisible(crossfadeCaption);
    addAndMakeVisible(crossfadeToggle);
    crossfadeToggle.onClick = [this]
    {
        playlist.setCrossfadeEnabled(!playlist.isCrossfadeEnabled());
        updateCrossfadeToggleText();
        crossfadeSlider.setEnabled(playlist.isCrossfadeEnabled());

        if (onPlaybackSettingsChanged)
            onPlaybackSettingsChanged();
    };

    crossfadeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    crossfadeSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 22);
    crossfadeSlider.setRange(PlaylistEngine::kMinCrossfadeSeconds,
                              PlaylistEngine::kMaxCrossfadeSeconds, 0.5);
    crossfadeSlider.setTextValueSuffix(" s");
    crossfadeSlider.onValueChange = [this]
    {
        playlist.setCrossfadeSeconds(crossfadeSlider.getValue());

        if (onPlaybackSettingsChanged)
            onPlaybackSettingsChanged();
    };
    addAndMakeVisible(crossfadeSlider);

    updateLoopToggleText();
    addAndMakeVisible(loopCaption);
    addAndMakeVisible(loopToggle);
    loopToggle.onClick = [this]
    {
        playlist.setLoopEnabled(!playlist.isLoopEnabled());
        updateLoopToggleText();
        loopGapSlider.setEnabled(playlist.isLoopEnabled());

        if (onPlaybackSettingsChanged)
            onPlaybackSettingsChanged();
    };

    loopGapSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    loopGapSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 22);
    loopGapSlider.setRange(0.0, PlaylistEngine::kMaxLoopGapSeconds, 0.1);
    loopGapSlider.textFromValueFunction = [](double value)
    {
        // "0.0 s" would read as a setting rather than as "straight back
        // round with no break", which is what it actually means.
        return value <= 0.0 ? juce::String("No gap") : juce::String(value, 1) + " s";
    };
    loopGapSlider.onValueChange = [this]
    {
        playlist.setLoopGapSeconds(loopGapSlider.getValue());

        if (onPlaybackSettingsChanged)
            onPlaybackSettingsChanged();
    };
    addAndMakeVisible(loopGapSlider);

    addAndMakeVisible(fadeOutCaption);
    fadeOutSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    fadeOutSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 22);
    fadeOutSlider.setRange(1.0, 20.0, 0.5);
    fadeOutSlider.setTextValueSuffix(" s");
    fadeOutSlider.onValueChange = [this] { if (onPlaybackSettingsChanged) onPlaybackSettingsChanged(); };
    addAndMakeVisible(fadeOutSlider);

    addAndMakeVisible(skipButton);
    skipButton.onClick = [this] { playlist.skipToNext(); };

    // Windows' own media panel and the keyboard's media keys, routed
    // through the very same clicks a user would make - not straight into
    // the engine, which would leave the Play button still saying "Play"
    // while music came out. Same reasoning as keyPressed() below.
    systemMedia.onPlayPause = [this] { playButton.triggerClick(); };
    systemMedia.onStop = [this] { stopButton.triggerClick(); };
    systemMedia.onNext = [this] { skipButton.triggerClick(); };

    updateShuffleButtonText();
    addAndMakeVisible(shuffleButton);
    shuffleButton.onClick = [this]
    {
        playlist.setShuffle(!playlist.isShuffleEnabled());
        updateShuffleButtonText();
    };

    updateMuteButtonText();
    addAndMakeVisible(muteButton);
    muteButton.onClick = [this]
    {
        masterEngine.setMicMuted(!masterEngine.isMicMuted());
        updateMuteButtonText();
    };

    updateMonitorButtonText();
    addAndMakeVisible(monitorButton);
    monitorButton.onClick = [this]
    {
        masterEngine.setLocalMonitoring(!masterEngine.isLocalMonitoring());
        updateMonitorButtonText();
    };

    masterVolumeCaption.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(masterVolumeCaption);

    masterVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    masterVolumeSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 22);
    masterVolumeSlider.setRange(0.0, 100.0, 1.0);
    masterVolumeSlider.setTextValueSuffix("%");
    masterVolumeSlider.setValue(100.0, juce::dontSendNotification);
    masterVolumeSlider.onValueChange = [this]
    {
        auto gain = (float) (masterVolumeSlider.getValue() / 100.0);
        masterEngine.setMasterGain(gain);

        if (onMasterVolumeChanged)
            onMasterVolumeChanged(gain);
    };
    addAndMakeVisible(masterVolumeSlider);

    micVolumeCaption.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(micVolumeCaption);

    micVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    micVolumeSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 22);
    micVolumeSlider.setRange(0.0, 100.0, 1.0);
    micVolumeSlider.setTextValueSuffix("%");
    micVolumeSlider.setValue(100.0, juce::dontSendNotification);
    micVolumeSlider.setTooltip("Your voice only. The music and sound effects stay where they are.");
    micVolumeSlider.onValueChange = [this]
    {
        auto gain = (float) (micVolumeSlider.getValue() / 100.0);
        masterEngine.setMicGain(gain);

        if (onMicVolumeChanged)
            onMicVolumeChanged(gain);
    };
    addAndMakeVisible(micVolumeSlider);

    addAndMakeVisible(playlistButton);
    playlistButton.onClick = [this] { if (onTogglePlaylist) onTogglePlaylist(); };

    addAndMakeVisible(libraryButton);
    libraryButton.onClick = [this] { if (onToggleLibrary) onToggleLibrary(); };

    addAndMakeVisible(voiceFxButton);
    voiceFxButton.onClick = [this] { if (onToggleVoiceFx) onToggleVoiceFx(); };

    addAndMakeVisible(soundboardButton);
    soundboardButton.onClick = [this] { if (onToggleSoundboard) onToggleSoundboard(); };

    addAndMakeVisible(scenesButton);
    scenesButton.onClick = [this] { if (onToggleScenes) onToggleScenes(); };

    addAndMakeVisible(settingsButton);
    settingsButton.onClick = [onSettingsClickedToUse] { if (onSettingsClickedToUse) onSettingsClickedToUse(); };

    // So the keyboard shortcuts work as soon as the window is focused,
    // without having to click something first.
    setWantsKeyboardFocus(true);

    // What a sprite skin knows each control by - "button.transport.stop",
    // "icon.toggle.shuffle", "slider.thumb.master". The names are listed
    // in SkinSpriteNames.h, which the skin-builder tool reads, so a new
    // control needs adding there too. (Play's id flips to
    // transport.pause while playing - see updatePlayButtonText().)
    stopButton.setComponentID("transport.stop");
    fadeOutButton.setComponentID("transport.fadeout");
    skipButton.setComponentID("transport.skip");
    shuffleButton.setComponentID("toggle.shuffle");
    muteButton.setComponentID("toggle.mute");
    monitorButton.setComponentID("toggle.monitor");
    crossfadeToggle.setComponentID("toggle.crossfade");
    loopToggle.setComponentID("toggle.loop");
    playlistButton.setComponentID("open.playlist");
    libraryButton.setComponentID("open.library");
    voiceFxButton.setComponentID("open.voicefx");
    soundboardButton.setComponentID("open.soundboard");
    scenesButton.setComponentID("open.scenes");
    settingsButton.setComponentID("open.settings");
    crossfadeSlider.setComponentID("crossfade");
    loopGapSlider.setComponentID("loopgap");
    fadeOutSlider.setComponentID("fadeout");
    masterVolumeSlider.setComponentID("master");
    micVolumeSlider.setComponentID("mic");

    startTimer(500);

    // The label colours this component owns. Also re-applied on a
    // skin change - see lookAndFeelChanged().
    lookAndFeelChanged();

    // setContentOwned(..., true) resizes the window to fit this
    // component's own size, so an explicit size here IS the window size.
    // Tall enough for every row PLUS the warning banner and monitor hint
    // both showing at once - the worst case, not just the common one.
    setSize(640, 596);
}

bool PlayerComponent::keyPressed(const juce::KeyPress& key)
{
    // Deliberately the same set every media player and video site uses,
    // rather than anything clever nobody would guess.
    if (key == juce::KeyPress::spaceKey)
    {
        playButton.triggerClick();
        return true;
    }

    if (key.getTextCharacter() == 's' || key.getTextCharacter() == 'S')
    {
        stopButton.triggerClick();
        return true;
    }

    if (key.getTextCharacter() == 'm' || key.getTextCharacter() == 'M')
    {
        muteButton.triggerClick();
        return true;
    }

    // Escape is the panic key: silence every soundboard voice, and
    // deliberately NOT the music - "I fired the wrong effect" and "end
    // the session" are different emergencies, and Stop already covers
    // the second one.
    if (key == juce::KeyPress::escapeKey)
    {
        masterEngine.getSoundboard().stopAllVoices();
        return true;
    }

    if (key == juce::KeyPress::rightKey)
    {
        skipButton.triggerClick();
        return true;
    }

    // Volume in steps of 5, which is a usable nudge on a 0-100 fader.
    if (key == juce::KeyPress::upKey || key == juce::KeyPress::downKey)
    {
        auto step = key == juce::KeyPress::upKey ? 5.0 : -5.0;
        masterVolumeSlider.setValue(masterVolumeSlider.getValue() + step,
                                     juce::sendNotificationSync);
        return true;
    }

    return false;
}

void PlayerComponent::setDiscordStatus(const juce::String& text)
{
    discordStatusLabel.setText(text, juce::dontSendNotification);
}

void PlayerComponent::setUpdateAvailable(const juce::String& version, const juce::URL& releasePage)
{
    // HyperlinkButton opens its URL in the default browser when clicked.
    // The address is on the tooltip too, so it can be read before
    // clicking - it's a link to a download page, and people should be
    // able to see where it goes.
    updateLink.setButtonText("Update available: " + version);
    updateLink.setURL(releasePage);
    updateLink.setTooltip("Opens " + releasePage.toString(false) + " in your browser");
    updateLink.setFont(juce::Font(juce::FontOptions(13.0f, juce::Font::bold)), false,
                        juce::Justification::centredRight);
    updateLink.setVisible(true);
    resized();
}

void PlayerComponent::setMicVolume(float volume)
{
    micVolumeSlider.setValue(juce::jlimit(0.0, 100.0, volume * 100.0), juce::dontSendNotification);
    masterEngine.setMicGain(volume);
}

void PlayerComponent::setMasterVolume(float volume)
{
    // dontSendNotification: this is restoring a saved value, not the user
    // moving the fader, so it must not write straight back to settings.
    masterVolumeSlider.setValue(juce::jlimit(0.0, 100.0, volume * 100.0), juce::dontSendNotification);
    masterEngine.setMasterGain(volume);
}

void PlayerComponent::setMasterVolumeChangedCallback(std::function<void(float)> callback)
{
    onMasterVolumeChanged = std::move(callback);
}

void PlayerComponent::setDiscordConfigured(bool configured)
{
    discordConfigured = configured;
    updateMonitorHint();
}

void PlayerComponent::updatePlayButtonText()
{
    // "Pause" rather than "Stop" now that a real Stop sits next to it -
    // two buttons both saying Stop, doing different things, would be
    // worse than either.
    auto showPause = playlist.isPlaying() && !playlist.isFadingOut();
    playButton.setButtonText(showPause ? "Pause" : "Play");
    playButton.setComponentID(showPause ? "transport.pause" : "transport.play");

    stopButton.setEnabled(playlist.isPlaying());
    fadeOutButton.setEnabled(playlist.isPlaying() && !playlist.isFadingOut());

    // Stacked, because the button is as narrow as Play and Stop beside it
    // and "Fade out" on one line would either shrink to nothing or force
    // the whole row wider. drawButtonText already lays out two lines.
    fadeOutButton.setButtonText(playlist.isFadingOut() ? "Fading..." : "Fade\nout");
}

void PlayerComponent::updateCrossfadeToggleText()
{
    crossfadeToggle.setButtonText(playlist.isCrossfadeEnabled() ? "On" : "Off");
    crossfadeToggle.setToggleState(playlist.isCrossfadeEnabled(), juce::dontSendNotification);
}

void PlayerComponent::updateLoopToggleText()
{
    loopToggle.setButtonText(playlist.isLoopEnabled() ? "On" : "Off");
    loopToggle.setToggleState(playlist.isLoopEnabled(), juce::dontSendNotification);
}

void PlayerComponent::setPlaybackSettings(bool crossfadeEnabled, double crossfadeSeconds,
                                           double fadeOutSecondsToUse,
                                           bool loopEnabled, double loopGapSeconds)
{
    playlist.setCrossfadeEnabled(crossfadeEnabled);
    playlist.setCrossfadeSeconds(crossfadeSeconds);
    playlist.setLoopEnabled(loopEnabled);
    playlist.setLoopGapSeconds(loopGapSeconds);

    // dontSendNotification: restoring saved values, not the user changing
    // them, so this must not write straight back to settings.
    crossfadeSlider.setValue(playlist.getCrossfadeSeconds(), juce::dontSendNotification);
    crossfadeSlider.setEnabled(crossfadeEnabled);
    fadeOutSlider.setValue(fadeOutSecondsToUse, juce::dontSendNotification);

    loopGapSlider.setValue(playlist.getLoopGapSeconds(), juce::dontSendNotification);
    loopGapSlider.setEnabled(loopEnabled);

    updateCrossfadeToggleText();
    updateLoopToggleText();
}

void PlayerComponent::setPlaybackSettingsChangedCallback(std::function<void()> callback)
{
    onPlaybackSettingsChanged = std::move(callback);
}

void PlayerComponent::updateMonitorHint()
{
    // Only worth saying when it actually means total silence. With
    // Discord configured, Monitor off is the normal, correct state - the
    // host hears the mix through the call - so nagging about it there
    // would just be noise.
    auto silent = !masterEngine.isLocalMonitoring() && !discordConfigured;
    auto text = silent ? juce::String("Monitor is off, so nothing is audible - turn it on to hear the mix "
                                        "through this computer's speakers.")
                        : juce::String();

    if (monitorHintLabel.getText() == text)
        return;

    monitorHintLabel.setText(text, juce::dontSendNotification);
    resized(); // the hint's presence changes how much height everything below it gets
}

void PlayerComponent::setWarningBanner(const juce::String& text)
{
    warningBannerLabel.setText(text, juce::dontSendNotification);
    resized(); // the banner's presence changes how much height everything below it gets
}

void PlayerComponent::timerCallback()
{
    // The now-playing readout repaints itself on its own timer - it has
    // to, for the spectrum - so there is nothing to push into it here.

    // Shuffle/mute can also change via the Stream Deck plugin's
    // ControlServer commands, and monitoring flips off when Discord
    // connects - refresh the labels here so external changes show up.
    refreshToggleStates();

    publishSystemMediaControls();
}

void PlayerComponent::publishSystemMediaControls()
{
    const auto file = playlist.getCurrentTrackFile();

    // Status BEFORE the track, so the session is never briefly published
    // with the wrong one - see SystemMediaControls.h. hardStop() clears
    // the current track, and no track is what should stop an overlay
    // reporting us at all; a pause still has a track to show.
    systemMedia.setStatus(file == juce::File()  ? SystemMediaControls::Status::closed
                           : playlist.isPlaying() ? SystemMediaControls::Status::playing
                                                  : SystemMediaControls::Status::paused);

    SystemMediaControls::Track track;
    track.file = file;

    if (file != juce::File())
    {
        const auto name = inkwyrd::trackNameFor(file, trackMetadata);
        const auto metadata = trackMetadata.get(file);

        track.title = name.title;
        track.artist = name.artist;
        track.album = metadata.album;
        track.trackNumber = metadata.trackNumber;
    }

    systemMedia.setTrack(track);
}

void PlayerComponent::updateShuffleButtonText()
{
    shuffleButton.setButtonText(playlist.isShuffleEnabled() ? "Shuffle: On" : "Shuffle: Off");

    // Real toggle state as well as the words, so a skin can light the
    // button up ("@on") - the text alone told a sprite nothing.
    // dontSendNotification: this mirrors the engine, it isn't a click.
    shuffleButton.setToggleState(playlist.isShuffleEnabled(), juce::dontSendNotification);
}

void PlayerComponent::updateMuteButtonText()
{
    muteButton.setButtonText(masterEngine.isMicMuted() ? "Mic: Muted" : "Mic: Live");
    muteButton.setToggleState(masterEngine.isMicMuted(), juce::dontSendNotification);
}

void PlayerComponent::updateMonitorButtonText()
{
    monitorButton.setButtonText(masterEngine.isLocalMonitoring() ? "Monitor: On" : "Monitor: Off");
    monitorButton.setToggleState(masterEngine.isLocalMonitoring(), juce::dontSendNotification);
}

void PlayerComponent::refreshToggleStates()
{
    updateShuffleButtonText();
    updateMuteButtonText();
    updateMonitorButtonText();
    updatePlayButtonText();
    updateMonitorHint();
}

void PlayerComponent::resized()
{
    auto area = getLocalBounds().reduced(kMargin);

    auto headerRow = area.removeFromTop(26);
    settingsButton.setBounds(headerRow.removeFromRight(90));
    headerRow.removeFromRight(8);

    if (updateLink.isVisible())
    {
        updateLink.setBounds(headerRow.removeFromRight(juce::jmin(240, headerRow.getWidth() / 2)));
        headerRow.removeFromRight(8);
    }

    discordStatusLabel.setBounds(headerRow);
    area.removeFromTop(8);

    if (warningBannerLabel.getText().isNotEmpty())
    {
        warningBannerLabel.setBounds(area.removeFromTop(22));
        area.removeFromTop(8);
    }
    else
    {
        warningBannerLabel.setBounds(0, 0, 0, 0);
    }

    if (monitorHintLabel.getText().isNotEmpty())
    {
        monitorHintLabel.setBounds(area.removeFromTop(20));
        area.removeFromTop(6);
    }
    else
    {
        monitorHintLabel.setBounds(0, 0, 0, 0);
    }

    // The screen gets a fixed, generous share off the top. Fixed rather
    // than proportional because the rows below it have real minimum
    // heights - letting the display grow with the window would squeeze
    // the transport before it squeezed anything decorative.
    if (nowPlaying != nullptr)
    {
        nowPlaying->setBounds(area.removeFromTop(juce::jmin(224, juce::jmax(150, area.getHeight() - 150))));
        area.removeFromTop(10);
    }

    // Widths are measured from the text, with the old fixed widths as the
    // minimum. A skin's font can be much wider than Segoe UI (Silkscreen
    // is), and JUCE squeezes text that doesn't fit rather than clipping it -
    // which is what made labels look crushed under a pixel font. Every
    // label a button can show is measured, so the layout doesn't jump when
    // "Mic: Live" becomes "Mic: Muted". Sliders take what's left.
    constexpr int rowGap = 8;

    auto fittedButtonWidth = [](int rowHeight, int minimum, std::initializer_list<const char*> texts)
    {
        auto font = InkwyrdLookAndFeel::buttonFont(rowHeight);
        int widest = 0;
        for (auto* text : texts)
            widest = juce::jmax(widest, juce::GlyphArrangement::getStringWidthInt(font, text));
        return juce::jmax(minimum, widest + 20); // drawButtonText insets the text 8px a side
    };

    auto fittedLabelWidth = [](juce::Label& label, int minimum)
    {
        auto font = label.getLookAndFeel().getLabelFont(label);
        return juce::jmax(minimum, juce::GlyphArrangement::getStringWidthInt(font, label.getText())
                                    + label.getBorderSize().getLeftAndRight() + 2);
    };

    // A slider's value box, sized for the longest thing it can say.
    auto fitValueBox = [](juce::Slider& slider, int minimum, std::initializer_list<const char*> samples)
    {
        auto font = InkwyrdLookAndFeel::labelFont(15.0f);
        int widest = 0;
        for (auto* sample : samples)
            widest = juce::jmax(widest, juce::GlyphArrangement::getStringWidthInt(font, sample));

        auto width = juce::jmax(minimum, widest + 12);
        if (slider.getTextBoxWidth() != width)
            slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, width, 22);
        return width;
    };

    fitValueBox(crossfadeSlider, 52, { "15.0 s" });
    fitValueBox(loopGapSlider, 60, { "No gap", "10.0 s" });
    fitValueBox(fadeOutSlider, 52, { "20.0 s" });
    fitValueBox(masterVolumeSlider, 48, { "100%" });
    fitValueBox(micVolumeSlider, 48, { "100%" });

    // Row one is the transport - the things pressed during a session.
    auto buttonRow = area.removeFromTop(32);
    auto h1 = buttonRow.getHeight();
    playButton.setBounds(buttonRow.removeFromLeft(fittedButtonWidth(h1, 80, { "Play", "Pause" })));
    buttonRow.removeFromLeft(rowGap);
    stopButton.setBounds(buttonRow.removeFromLeft(fittedButtonWidth(h1, 70, { "Stop" })));
    buttonRow.removeFromLeft(rowGap);
    // Measured per LINE, not on the whole label: the widest thing this
    // button ever shows on one line is "Fading...", and sizing it to the
    // two stacked words plus a newline would leave it needlessly wide.
    fadeOutButton.setBounds(buttonRow.removeFromLeft(fittedButtonWidth(h1, 80, { "Fading...", "Fade" })));
    buttonRow.removeFromLeft(rowGap);
    skipButton.setBounds(buttonRow.removeFromLeft(fittedButtonWidth(h1, 80, { "Skip" })));
    buttonRow.removeFromLeft(rowGap);
    shuffleButton.setBounds(buttonRow.removeFromLeft(fittedButtonWidth(h1, 110, { "Shuffle: On", "Shuffle: Off" })));

    area.removeFromTop(8);

    // Row two is how the app behaves - set once and mostly left alone.
    auto settingsRow = area.removeFromTop(28);
    auto h2 = settingsRow.getHeight();
    muteButton.setBounds(settingsRow.removeFromLeft(fittedButtonWidth(h2, 100, { "Mic: Muted", "Mic: Live" })));
    settingsRow.removeFromLeft(rowGap);
    monitorButton.setBounds(settingsRow.removeFromLeft(fittedButtonWidth(h2, 120, { "Monitor: On", "Monitor: Off" })));
    settingsRow.removeFromLeft(18);
    crossfadeCaption.setBounds(settingsRow.removeFromLeft(fittedLabelWidth(crossfadeCaption, 68)));
    crossfadeToggle.setBounds(settingsRow.removeFromLeft(fittedButtonWidth(h2, 46, { "On", "Off" })));
    settingsRow.removeFromLeft(4);
    // Up to the old 140px, so the built-in look is laid out exactly as
    // before; narrower only when a wider font has taken the room.
    crossfadeSlider.setBounds(settingsRow.removeFromLeft(juce::jmin(140, settingsRow.getWidth())));
    area.removeFromTop(8);

    auto loopRow = area.removeFromTop(28);
    loopCaption.setBounds(loopRow.removeFromLeft(fittedLabelWidth(loopCaption, 66)));
    loopToggle.setBounds(loopRow.removeFromLeft(fittedButtonWidth(loopRow.getHeight(), 46, { "On", "Off" })));
    loopRow.removeFromLeft(4);

    // The two sliders on this row share what's left after the caption.
    auto fadeCaptionWidth = fittedLabelWidth(fadeOutCaption, 70);
    auto eachSlider = juce::jlimit(80, 140, (loopRow.getWidth() - 18 - fadeCaptionWidth) / 2);
    loopGapSlider.setBounds(loopRow.removeFromLeft(eachSlider));
    loopRow.removeFromLeft(18);
    fadeOutCaption.setBounds(loopRow.removeFromLeft(fadeCaptionWidth));
    fadeOutSlider.setBounds(loopRow.removeFromLeft(eachSlider));
    area.removeFromTop(8);

    // Row three: your mic's volume on the left, the master on the right -
    // the two levels someone reaches for mid-session.
    auto volumeRow = area.removeFromTop(28);
    masterVolumeSlider.setBounds(volumeRow.removeFromRight(180));
    volumeRow.removeFromRight(12);
    masterVolumeCaption.setBounds(volumeRow.removeFromRight(fittedLabelWidth(masterVolumeCaption, 56)));

    micVolumeCaption.setBounds(volumeRow.removeFromLeft(fittedLabelWidth(micVolumeCaption, 40)));
    volumeRow.removeFromLeft(rowGap);
    micVolumeSlider.setBounds(volumeRow.removeFromLeft(juce::jmin(180, volumeRow.getWidth() - 12)));
    area.removeFromTop(8);

    // Row four: one activator per satellite window. Every window gets a
    // way back - closing one with its X used to strand it.
    //
    // Anchored to the BOTTOM rather than stacked after the row above it.
    // The window is sized for the worst case (warning banner AND monitor
    // hint both showing), so on the common run where neither does, that
    // spare height would otherwise pool as dead space under this row
    // instead of above it.
    auto activatorRow = area.removeFromBottom(28);
    juce::TextButton* activators[] = { &playlistButton, &libraryButton,
                                        &voiceFxButton, &soundboardButton, &scenesButton };

    constexpr int gap = 8;
    constexpr int count = (int) std::size(activators);
    auto buttonWidth = (activatorRow.getWidth() - gap * (count - 1)) / count;

    for (auto* button : activators)
    {
        button->setBounds(activatorRow.removeFromLeft(buttonWidth));
        activatorRow.removeFromLeft(gap);
    }
}

// Label colours are COPIES of the palette taken when the component is
// built, so a skin change has to re-apply them - JUCE calls this on
// every child when a window sends a look-and-feel change.
void PlayerComponent::lookAndFeelChanged()
{
    discordStatusLabel.setColour(juce::Label::textColourId, inkwyrd::theme::textDim);
    warningBannerLabel.setColour(juce::Label::textColourId, inkwyrd::theme::warning);

    // Accent, not warning: an update is good news, not a problem.
    updateLink.setColour(juce::HyperlinkButton::textColourId, inkwyrd::theme::accent);
    monitorHintLabel.setColour(juce::Label::textColourId, inkwyrd::theme::warning);

    // A muted mic lights up as a warning, not in the accent green every
    // other engaged toggle uses: "muted" is the state someone needs to
    // notice, not a feature being on.
    muteButton.setColour(juce::TextButton::buttonOnColourId, inkwyrd::theme::warning.withAlpha(0.35f));
    muteButton.setColour(juce::TextButton::textColourOnId, inkwyrd::theme::warning);
}
