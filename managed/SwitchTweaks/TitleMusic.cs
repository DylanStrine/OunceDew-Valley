// SPDX-License-Identifier: MIT
//
// Title screen music. If the music is muted (volume 0) when the game gets to a track, the game drops
// the request without making the track, so unmuting later stays silent until another track is asked
// for. Here the track is asked for again when that has happened and the volume is up. The music's
// state is also logged whenever it changes at the title (with debug_logs.txt).

using StardewModdingAPI;
using StardewValley;
using StardewValley.Menus;

namespace SwitchTweaks;

internal static class TitleMusic
{
    private const int LogLimit = 60;
    private static string Last = "";
    private static int Logged;
    private static string? AskedAgain;

    /// <summary>Main thread, after each update.</summary>
    public static void OnUpdateTicked(IMonitor monitor)
    {
        if (Game1.activeClickableMenu is not TitleMenu || Game1.options == null)
            return;

        string track = Game1.requestedMusicTrack;
        var song = Game1.currentSong;
        if (ModEntry.DebugLogs && Logged < LogLimit)
        {
            // volumes rounded down to "off / fading / on", so a fade isn't a line per frame
            string Level(float now, float target) => now <= 0 ? "0" : now < target ? "fading" : "up";
            string state = $"asked for '{track}'{(Game1.requestedMusicDirty ? " (not started yet)" : "")}, song {(song == null ? "none" : $"'{song.Name}' {(song.IsPlaying ? "playing" : song.IsStopped ? "stopped" : "not playing")}")}, " +
                $"music volume {Game1.options.musicVolumeLevel:0.##} ({Level(Game1.musicPlayerVolume, Game1.options.musicVolumeLevel)}), ambient volume {Game1.options.ambientVolumeLevel:0.##} ({Level(Game1.ambientPlayerVolume, Game1.options.ambientVolumeLevel)})";
            if (state != Last)
            {
                Last = state;
                Logged++;
                monitor.Log("title music: " + state, LogLevel.Trace);
            }
        }

        bool muted = Game1.options.musicVolumeLevel <= 0 && Game1.options.ambientVolumeLevel <= 0;
        if (muted)
        {
            AskedAgain = null; // unmuting may ask once more
            return;
        }
        if (string.IsNullOrEmpty(track) || track is "none" or "silence" || Game1.requestedMusicDirty || track == AskedAgain)
            return;
        if (song == null || (song.IsStopped && !song.IsPlaying))
        {
            AskedAgain = track;
            Game1.requestedMusicDirty = true;
            monitor.Log($"title music: '{track}' isn't playing though the volume is up; asking for it again.", LogLevel.Trace);
        }
    }
}
