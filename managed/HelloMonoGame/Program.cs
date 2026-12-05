// SPDX-License-Identifier: MIT
//
// HelloMonoGame: stage 2 of the Switch 2 port, MonoGame (DesktopGL 3.8.0.1641, as Stardew
// Valley uses) on the Switch 2 CoreCLR host (host/, built with APP=monogame).
//
// One Game that exercises what Stardew needs from MonoGame, all logged to hello.log:
//   - graphics: clears the screen to a slowly changing color and draws a generated texture with
//     SpriteBatch, moved by the left stick;
//   - a frame counter and frame rate every 60 frames;
//   - input: GamePad.GetState(PlayerIndex.One), logging button and stick changes;
//   - audio: a SoundEffect beep at start, and a DynamicSoundEffectInstance tone for the first
//     3 seconds and then while A is held (the right stick bends its pitch).
// Plus (Start) exits. No content files: everything is made in code.

using System.Runtime.InteropServices;
using Microsoft.Xna.Framework;
using Microsoft.Xna.Framework.Audio;
using Microsoft.Xna.Framework.Graphics;
using Microsoft.Xna.Framework.Input;

namespace HelloMonoGame;

public static class Program
{
    const string Dir = "/switch/dotnet-monogame";
    static StreamWriter? _log;
    static readonly System.Diagnostics.Stopwatch Clock = System.Diagnostics.Stopwatch.StartNew();

    public static void Log(string message)
    {
        string line = $"[{Clock.Elapsed.TotalSeconds,8:0.000}] {message}";
        Console.WriteLine(line);
        _log?.WriteLine(line);
    }

    [UnmanagedCallersOnly]
    public static int Run()
    {
        try
        {
            _log = new StreamWriter(Path.Combine(Dir, "hello.log"), append: false) { AutoFlush = true };
            Log($"HelloMonoGame on .NET {Environment.Version}, {RuntimeInformation.OSDescription}");
            Log($"MonoGame {typeof(Game).Assembly.GetName().Version}");
            Log("Creating the Game (SDL2 window, GL context)...");
            using var game = new HelloGame();
            Log("Game.Run...");
            game.Run();
            Log($"Game.Run returned after {game.Frames} frames. DONE");
            return 0;
        }
        catch (Exception e)
        {
            Log("FATAL: " + e);
            return 1;
        }
    }
}

public sealed class HelloGame : Game
{
    readonly GraphicsDeviceManager _graphics;
    SpriteBatch? _batch;
    Texture2D? _texture;
    SoundEffect? _beep;
    DynamicSoundEffectInstance? _tone;
    double _phase;
    float _toneBend;
    bool _toneWanted = true;
    GamePadState _lastPad;
    Vector2 _position = new(600, 320);
    public long Frames;
    long _framesAtLastReport;
    double _timeAtLastReport;

    const int SampleRate = 44100;

    static void Log(string message) => Program.Log(message);

    public HelloGame()
    {
        _graphics = new GraphicsDeviceManager(this)
        {
            PreferredBackBufferWidth = 1280,
            PreferredBackBufferHeight = 720,
            SynchronizeWithVerticalRetrace = true,
        };
        IsFixedTimeStep = false;
        Log("Game constructed");
    }

    protected override void Initialize()
    {
        Log($"Initialize: adapter {GraphicsAdapter.DefaultAdapter.Description}, " +
            $"back buffer {GraphicsDevice.PresentationParameters.BackBufferWidth}x{GraphicsDevice.PresentationParameters.BackBufferHeight}, " +
            $"profile {GraphicsDevice.GraphicsProfile}, window {Window.ClientBounds}");
        for (int i = 0; i < 4; i++)
        {
            var caps = GamePad.GetCapabilities((PlayerIndex)i);
            Log($"GamePad {i}: connected {caps.IsConnected}, type {caps.GamePadType}, name \"{caps.DisplayName}\"");
        }
        base.Initialize();
    }

    protected override void LoadContent()
    {
        _batch = new SpriteBatch(GraphicsDevice);

        // A 64x64 checkerboard with a border, so the texture's orientation and filtering show.
        const int size = 64;
        var pixels = new Color[size * size];
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++)
            {
                bool border = x < 3 || y < 3 || x >= size - 3 || y >= size - 3;
                bool check = ((x / 8) + (y / 8)) % 2 == 0;
                pixels[y * size + x] = border ? Color.White : check ? Color.OrangeRed : Color.Gold;
            }
        _texture = new Texture2D(GraphicsDevice, size, size);
        _texture.SetData(pixels);
        Log("Texture created");

        try
        {
            _beep = new SoundEffect(MakeTone(880, 0.25, 0.4), SampleRate, AudioChannels.Mono);
            _beep.Play();
            Log($"SoundEffect beep playing ({_beep.Duration.TotalMilliseconds:0} ms)");

            _tone = new DynamicSoundEffectInstance(SampleRate, AudioChannels.Mono);
            _tone.BufferNeeded += (_, _) => SubmitTone();
            SubmitTone();
            SubmitTone();
            _tone.Play();
            Log("DynamicSoundEffectInstance tone playing");
        }
        catch (Exception e)
        {
            Log("Audio failed: " + e);
        }
    }

    static byte[] MakeTone(double frequency, double seconds, double volume)
    {
        int samples = (int)(SampleRate * seconds);
        var data = new byte[samples * 2];
        for (int i = 0; i < samples; i++)
        {
            double fade = Math.Min(1.0, Math.Min(i, samples - i) / 400.0);
            short s = (short)(Math.Sin(2 * Math.PI * frequency * i / SampleRate) * volume * fade * short.MaxValue);
            data[2 * i] = (byte)s;
            data[2 * i + 1] = (byte)(s >> 8);
        }
        return data;
    }

    // 50 ms of a 440 Hz tone (bent by the right stick), or silence when it is not wanted.
    void SubmitTone()
    {
        if (_tone == null) return;
        int samples = SampleRate / 20;
        var data = new byte[samples * 2];
        double frequency = 440 * Math.Pow(2, _toneBend);
        if (_toneWanted)
        {
            for (int i = 0; i < samples; i++)
            {
                short s = (short)(Math.Sin(_phase) * 0.25 * short.MaxValue);
                _phase += 2 * Math.PI * frequency / SampleRate;
                data[2 * i] = (byte)s;
                data[2 * i + 1] = (byte)(s >> 8);
            }
            _phase %= 2 * Math.PI;
        }
        _tone.SubmitBuffer(data);
    }

    protected override void Update(GameTime gameTime)
    {
        var pad = GamePad.GetState(PlayerIndex.One);
        if (pad.IsConnected != _lastPad.IsConnected)
            Log($"GamePad 1 {(pad.IsConnected ? "connected" : "disconnected")}");
        if (pad.Buttons != _lastPad.Buttons || pad.DPad != _lastPad.DPad)
            Log($"Buttons: {Describe(pad)}");
        if (Moved(pad.ThumbSticks.Left, _lastPad.ThumbSticks.Left) || Moved(pad.ThumbSticks.Right, _lastPad.ThumbSticks.Right)
            || Math.Abs(pad.Triggers.Left - _lastPad.Triggers.Left) > 0.2f || Math.Abs(pad.Triggers.Right - _lastPad.Triggers.Right) > 0.2f)
            Log($"Sticks: left {pad.ThumbSticks.Left}, right {pad.ThumbSticks.Right}, triggers {pad.Triggers.Left:0.00}/{pad.Triggers.Right:0.00}");
        _lastPad = pad;

        if (pad.Buttons.Start == ButtonState.Pressed || Keyboard.GetState().IsKeyDown(Keys.Escape))
        {
            Log("Plus pressed: exiting");
            Exit();
        }

        var dt = (float)gameTime.ElapsedGameTime.TotalSeconds;
        _position += new Vector2(pad.ThumbSticks.Left.X, -pad.ThumbSticks.Left.Y) * 600 * dt;
        _position = Vector2.Clamp(_position, Vector2.Zero, new Vector2(1280 - 128, 720 - 128));
        _toneBend = pad.ThumbSticks.Right.Y;
        _toneWanted = gameTime.TotalGameTime.TotalSeconds < 3 || pad.Buttons.A == ButtonState.Pressed;
        base.Update(gameTime);
    }

    static bool Moved(Vector2 a, Vector2 b) => Vector2.Distance(a, b) > 0.25f;

    static string Describe(GamePadState pad)
    {
        var down = new List<string>();
        void Check(string name, ButtonState state) { if (state == ButtonState.Pressed) down.Add(name); }
        Check("A", pad.Buttons.A); Check("B", pad.Buttons.B); Check("X", pad.Buttons.X); Check("Y", pad.Buttons.Y);
        Check("L", pad.Buttons.LeftShoulder); Check("R", pad.Buttons.RightShoulder);
        Check("Plus", pad.Buttons.Start); Check("Minus", pad.Buttons.Back); Check("Home", pad.Buttons.BigButton);
        Check("LStick", pad.Buttons.LeftStick); Check("RStick", pad.Buttons.RightStick);
        Check("Up", pad.DPad.Up); Check("Down", pad.DPad.Down); Check("Left", pad.DPad.Left); Check("Right", pad.DPad.Right);
        return down.Count == 0 ? "(none)" : string.Join(" ", down);
    }

    protected override void Draw(GameTime gameTime)
    {
        Frames++;
        double t = gameTime.TotalGameTime.TotalSeconds;
        if (Frames == 1)
            Log("First Draw");
        if (Frames % 60 == 0)
        {
            double fps = (Frames - _framesAtLastReport) / Math.Max(0.001, t - _timeAtLastReport);
            Log($"frame {Frames}, {fps:0.0} fps, GC heap {GC.GetTotalMemory(false) / 1024} KB");
            _framesAtLastReport = Frames;
            if (Frames % 300 == 0)
            {
                var joy = Joystick.GetCapabilities(0);
                Log($"input: GamePad 1-4 connected {GamePad.GetState(PlayerIndex.One).IsConnected}/{GamePad.GetState(PlayerIndex.Two).IsConnected}/" +
                    $"{GamePad.GetState(PlayerIndex.Three).IsConnected}/{GamePad.GetState(PlayerIndex.Four).IsConnected}, " +
                    $"joystick 0 connected {joy.IsConnected} \"{joy.DisplayName}\" ({joy.ButtonCount} buttons, {joy.AxisCount} axes), last index {Joystick.LastConnectedIndex}");
            }
            _timeAtLastReport = t;
        }

        var clear = new Color(
            (float)(0.35 + 0.25 * Math.Sin(t * 0.7)),
            (float)(0.45 + 0.25 * Math.Sin(t * 0.9 + 2)),
            (float)(0.65 + 0.25 * Math.Sin(t * 1.1 + 4)));
        GraphicsDevice.Clear(clear);

        _batch!.Begin(samplerState: SamplerState.PointClamp);
        _batch.Draw(_texture!, new Rectangle((int)_position.X, (int)_position.Y, 128, 128), Color.White);
        // A row of smaller copies that bob, to show SpriteBatch batching and tinting.
        for (int i = 0; i < 8; i++)
        {
            int x = 80 + i * 140;
            int y = 600 + (int)(20 * Math.Sin(t * 3 + i));
            _batch.Draw(_texture!, new Rectangle(x, y, 64, 64), Color.Lerp(Color.White, Color.CornflowerBlue, i / 7f));
        }
        _batch.End();
        base.Draw(gameTime);
    }

    protected override void UnloadContent()
    {
        _tone?.Dispose();
        _beep?.Dispose();
        _texture?.Dispose();
        _batch?.Dispose();
    }
}
