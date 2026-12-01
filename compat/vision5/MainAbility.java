package com.miaoweiwei.flowcast;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.Locale;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

import ohos.aafwk.ability.Ability;
import ohos.aafwk.content.Intent;
import ohos.agp.colors.RgbColor;
import ohos.agp.components.Button;
import ohos.agp.components.Component;
import ohos.agp.components.ComponentContainer;
import ohos.agp.components.DirectionalLayout;
import ohos.agp.components.Image;
import ohos.agp.components.StackLayout;
import ohos.agp.components.ScrollView;
import ohos.agp.components.Text;
import ohos.agp.components.element.ShapeElement;
import ohos.agp.utils.Color;
import ohos.agp.utils.LayoutAlignment;
import ohos.agp.utils.Point;
import ohos.agp.window.service.DisplayManager;
import ohos.agp.window.service.Display;
import ohos.agp.window.service.Window;
import ohos.agp.window.service.WindowManager.LayoutConfig;
import ohos.agp.window.dialog.CommonDialog;
import ohos.agp.window.dialog.ListDialog;
import ohos.agp.window.dialog.IDialog;
import ohos.multimodalinput.event.KeyEvent;
import ohos.data.DatabaseHelper;
import ohos.data.preferences.Preferences;
import ohos.media.codec.Codec;
import ohos.media.common.BufferInfo;
import ohos.media.common.Format;
import ohos.media.image.PixelMap;

public final class MainAbility extends Ability {
    private static final int MATCH = ComponentContainer.LayoutConfig.MATCH_PARENT;
    private static final int WRAP = ComponentContainer.LayoutConfig.MATCH_CONTENT;
    private static final int NV12 = 21;
    private static final int MAX_PACKET = 8_000_000;
    private static final String SETTINGS_FILE = "flowcast_receiver";

    private DirectionalLayout panel;
    private Image picture;
    private Text status;
    private Text service;
    private Text metrics;
    private Text pairingCode;
    private Button pairingButton;
    private Button clearPairingButton;
    private Text clearPairingInfo;
    private final TvControlRequest clearRequest = new TvControlRequest();
    private TvControlRequest idleStop = new TvControlRequest();
    private String clearPairingResult = "";
    private static final String[] PAIRING_MODES = {"关闭", "首次连接输码", "每次连接都输码"};
    private volatile int pinMode;
    private int runningPinMode;
    private Text resolutionInfo;
    private Text negotiationInfo;
    private Text diagnosticInfo;
    private Text recentEvents;
    private Button settingsButton;
    private Button diagnosticsButton;
    private Button audioButton;
    private Button hidePanelButton;
    private Button fitButton;
    private Button fillButton;
    private Button liveButton;
    private Button reconnectButton;
    private Button exportButton;
    private DirectionalLayout settingsPane;
    private DirectionalLayout diagnosticsPane;
    private final Map<TvDisplayModes.Mode, Button> modeButtons = new LinkedHashMap<>();
    private TvDisplayModes modes;
    private volatile TvDisplayModes.Mode target;
    private int runningServiceFps;
    private Socket readyBridge;
    private Preferences preferences;
    private final TvSettings settings = new TvSettings();
    private volatile boolean audioEnabled;
    private volatile boolean fill;
    private int screenWidth;
    private int screenHeight;
    private float scale;
    private boolean foreground;
    private boolean originalKeep;
    private Boolean keepOn;
    private boolean restartRequested;
    private int revealKey = -1;
    private boolean nativePending;
    private static final class Stats {
        int requestedWidth, requestedHeight;
        int offeredWidth, offeredHeight;
        boolean ready, busy, idleForRestart;
        int completedId, status;
        int clients, videoFrames, audioFrames;
        int discoveryState;
        long session;
        String serviceName = "";

        static Stats read(DataInputStream input) throws IOException {
            Stats stats = new Stats();
            stats.requestedWidth = input.readInt();
            stats.requestedHeight = input.readInt();
            stats.offeredWidth = input.readInt();
            stats.offeredHeight = input.readInt();
            stats.ready = input.readInt() != 0;
            stats.busy = input.readInt() != 0;
            stats.completedId = input.readInt();
            stats.status = input.readInt();
            stats.clients = input.readInt();
            stats.videoFrames = input.readInt();
            stats.audioFrames = input.readInt();
            int nameBytes = input.readInt();
            if (nameBytes < 0 || nameBytes > 63) throw new IOException("无效的 AirPlay 名称长度");
            if (nameBytes > 0) {
                byte[] encoded = new byte[nameBytes];
                input.readFully(encoded);
                stats.serviceName = new String(encoded, StandardCharsets.UTF_8);
            }
            return stats;
        }
    }
    private Stats stats = new Stats();
    private String negotiationResult = "";
    private boolean exporting;
    private final TvDiagnostics diagnostics = new TvDiagnostics();
    private final TvPixels pixels = new TvPixels();
    private final TvAudio audio = new TvAudio();
    private final ExecutorService commands = Executors.newSingleThreadExecutor();
    private Button startButton;
    private Button stopButton;
    private PixelMap displayed;
    private TvMediaView media;
    private volatile TvMediaState receivedMedia = new TvMediaState();
    private boolean showingVideo;
    private volatile boolean starting;
    private volatile boolean closing;
    private volatile boolean destroyed;
    private volatile Codec decoder;
    private int decoderGeneration; // Bridge reader tracks successful decoder starts between stats replies.
    private volatile Boolean decoderLowLatencyRequested;
    private volatile Process core;
    private volatile ServerSocket listener;
    private volatile Socket bridge;
    private volatile int decoded;
    private volatile int connections;
    private volatile int pictureWidth;
    private volatile int pictureHeight;
    private TvVideoLayer videoLayer;
    private Runnable lastRender;
    private volatile TvLatestFrames latestFrames;
    private volatile int videoWidth;
    private volatile int videoHeight;
    private final AtomicBoolean pending = new AtomicBoolean();
    private final ExecutorService presentation = Executors.newSingleThreadExecutor(
        task -> new Thread(task, "FlowCast-presentation"));
    private final Object codecBufferLock = new Object();
    private static final class Frame {
        final Codec source;
        final PixelMap image;
        final int width, height;

        Frame(Codec source, PixelMap image, int width, int height) {
            this.source = source;
            this.image = image;
            this.width = width;
            this.height = height;
        }
    }

    private final AtomicBoolean drawScheduled = new AtomicBoolean();
    private final AtomicReference<Frame> readyPicture = new AtomicReference<>();
    private volatile int presented;

    @Override public void onStart(Intent intent) {
        super.onStart(intent);
        System.loadLibrary("flowcastpixel");
        preferences = new DatabaseHelper(this).getPreferences(SETTINGS_FILE);
        Window window = getWindow();
        originalKeep = window.getLayoutConfig().map(c -> (c.flags & LayoutConfig.MARK_SCREEN_ON_ALWAYS) != 0)
            .orElse(false);
        fullscreen();
        createPage();
        startReceiver();
    }

    private void fullscreen() {
        Window window = getWindow();
        applyLayoutFlag(window, LayoutConfig.MARK_FULL_SCREEN, true);
        window.setSystemBarStyle(LayoutConfig.SYSTEM_BAR_HIDE_NAVIGATION_AUTO
            | LayoutConfig.SYSTEM_BAR_HIDE_STATUS_AUTO | LayoutConfig.SYSTEM_BAR_OVERLAY_CONTENT);
    }

    @Override protected void onActive() {
        super.onActive();
        foreground = true;
        diagnostics.setForegroundActive(true);
        fullscreen();
        syncScreenOn();
    }

    @Override protected void onInactive() {
        diagnostics.setForegroundActive(false);
        super.onInactive();
    }

    @Override protected void onBackground() {
        foreground = false;
        diagnostics.setForegroundActive(false);
        syncScreenOn();
        super.onBackground();
    }

    private void applyLayoutFlag(Window window, int flag, boolean enabled) {
        // API 8's setLayoutFlags writes the actual FA window attributes. The
        // similarly named setWindowFlags only changes an internal AGP flag field.
        if (window.getLayoutConfig().map(c -> ((c.flags & flag) != 0) == enabled).orElse(false)) return;
        window.setLayoutFlags(enabled ? flag : 0, flag);
    }

    private void syncScreenOn() {
        boolean wanted = originalKeep || (foreground && (connections > 0 || (media != null && media.active())) && !closing && !destroyed);
        try {
            Window window = getWindow();
            applyLayoutFlag(window, LayoutConfig.MARK_SCREEN_ON_ALWAYS, wanted);
            keepOn = window.getLayoutConfig().map(c -> (c.flags & LayoutConfig.MARK_SCREEN_ON_ALWAYS) != 0)
                .orElse(null);
        } catch (RuntimeException ignored) {
            keepOn = null;
        }
    }

    private void createPage() {
        Point screen = new Point(1920, 1080);
        Display display = DisplayManager.getInstance().getDefaultDisplay(this).orElse(null);
        if (display != null) display.getRealSize(screen);
        screenWidth = Math.max(1, screen.getPointXToInt());
        screenHeight = Math.max(1, screen.getPointYToInt());
        scale = Math.min(screenWidth / 1280f, screenHeight / 720f);
        modes = TvDisplayModes.detect(screenWidth, screenHeight, display == null ? 30f : display.getRefreshRate(),
            new TvAvcProbe());
        target = modes.resolve(preferences.getString("resMode", "auto"));
        audioEnabled = preferences.getBoolean("audioEnabled", true);
        pinMode = preferences.getInt("pinMode", preferences.getBoolean("requirePin", false) ? 1 : 0);
        if (pinMode < 0 || pinMode >= PAIRING_MODES.length) pinMode = 2;
        fill = preferences.getBoolean("fillScreen", false);

        StackLayout root = new StackLayout(this);
        root.setWidth(MATCH);
        root.setHeight(MATCH);
        root.setBackground(shape(0xff000000, 0));
        picture = new Image(this);
        picture.setFocusedEffect(false);
        picture.setFocusBorderEnable(false);
        picture.setScaleMode(fill ? Image.ScaleMode.CLIP_CENTER : Image.ScaleMode.ZOOM_CENTER);
        picture.setClickedListener(component -> setPanelVisible(panel.getVisibility() != Component.VISIBLE));
        root.addComponent(picture, new StackLayout.LayoutConfig(MATCH, MATCH));
        try {
            videoLayer = new TvVideoLayer(this, this::repaintLastFrame);
            videoLayer.setClickedListener(component -> setPanelVisible(true));
            root.addComponent(videoLayer, new StackLayout.LayoutConfig(MATCH, MATCH));
        } catch (RuntimeException | LinkageError unavailable) {
            videoLayer = null;
        }

        media = new TvMediaView(this, root, screenWidth, screenHeight, this::sendCommand,
            id -> sendCommand(ByteBuffer.allocate(12).putInt(9).putLong(id).array()));
        media.setMuted(!audioEnabled);
        panel = column();
        panel.setPadding(px(28), px(20), px(28), px(16));
        panel.setBackground(shape(0xb3000000, 0));
        DirectionalLayout header = row(panel);
        header.addComponent(text("流光易显", 32, Color.WHITE), new DirectionalLayout.LayoutConfig(WRAP, WRAP));
        status = text("就绪", 19, new Color(0xff7cfc9a));
        status.setPadding(px(14), 0, 0, 0);
        header.addComponent(status, new DirectionalLayout.LayoutConfig(WRAP, WRAP));

        pairingCode = line(panel, "", 28);
        pairingCode.setVisibility(Component.HIDE);
        DirectionalLayout controls = row(panel);
        startButton = button(controls, "启动接收", this::startReceiver);
        stopButton = button(controls, "停止", this::stopFromPanel);
        settingsButton = button(controls, "设置", () -> openPane(settingsPane));
        style(startButton, true);
        style(stopButton, true);
        settingsPane = column();
        diagnosticsPane = column();
        createSettings();
        createDiagnostics();
        settingsPane.setVisibility(Component.HIDE);
        diagnosticsPane.setVisibility(Component.HIDE);
        panel.addComponent(settingsPane, new DirectionalLayout.LayoutConfig(MATCH, WRAP));
        panel.addComponent(diagnosticsPane, new DirectionalLayout.LayoutConfig(MATCH, WRAP));
        service = line(panel, "", 17);
        metrics = line(panel, "", 16);
        diagnosticsButton = button(row(panel), "诊断", () -> openPane(diagnosticsPane));
        root.addComponent(panel, new StackLayout.LayoutConfig(Math.min(px(1184), screenWidth - px(64)),
            WRAP, LayoutAlignment.CENTER));
        picture.setFocusable(Component.FOCUS_DISABLE);
        setUIContent(root);
        updateSelection();
        refresh();
    }

    private void createSettings() {
        line(settingsPane, "投屏分辨率", 18);
        DirectionalLayout sizes = row(settingsPane);
        for (TvDisplayModes.Mode mode : modes.choices) {
            modeButtons.put(mode, button(sizes, mode.label, () -> selectResolution(mode)));
        }
        resolutionInfo = line(settingsPane, "", 16);
        negotiationInfo = line(settingsPane, "", 16);
        DirectionalLayout negotiate = row(settingsPane);
        liveButton = button(negotiate, "原生协商（不断开）", this::negotiate);
        reconnectButton = button(negotiate, "重连应用", this::confirmReconnect);
        pairingButton = button(negotiate, "连接配对码", this::choosePairing);
        clearPairingButton = button(negotiate, "清除已配对设备", this::confirmClearPairing);
        clearPairingInfo = line(settingsPane, "", 16);
        DirectionalLayout playback = row(settingsPane);
        audioButton = button(playback, "投屏声音", this::toggleAudio);
        fitButton = button(playback, "等比适配", () -> changeFit(false));
        fillButton = button(playback, "铺满裁剪", () -> changeFit(true));
        hidePanelButton = button(playback, "隐藏面板", () -> setPanelVisible(false));
        line(settingsPane, "等比适配保留完整画面，铺满会裁掉边缘。遥控器按确认键显示面板。", 15);
    }

    private void createDiagnostics() {
        diagnosticInfo = line(diagnosticsPane, "", 16);
        recentEvents = line(diagnosticsPane, "", 15);
        DirectionalLayout operations = row(diagnosticsPane);
        exportButton = button(operations, "导出脱敏诊断", this::exportReport);
        button(operations, "重试会话资源", this::retryResources);
        button(operations, "全部事件", this::showEvents);
    }

    private DirectionalLayout column() {
        DirectionalLayout layout = new DirectionalLayout(this);
        layout.setOrientation(Component.VERTICAL);
        return layout;
    }

    private int px(int value) {
        return Math.max(value > 0 ? 1 : 0, Math.round(value * scale));
    }

    private DirectionalLayout row(DirectionalLayout parent) {
        DirectionalLayout row = new DirectionalLayout(this);
        row.setOrientation(Component.HORIZONTAL);
        row.setAlignment(LayoutAlignment.VERTICAL_CENTER);
        parent.addComponent(row, lineLayout());
        return row;
    }

    private DirectionalLayout.LayoutConfig lineLayout() {
        DirectionalLayout.LayoutConfig config = new DirectionalLayout.LayoutConfig(MATCH, WRAP);
        config.setMargins(0, 0, 0, px(7));
        return config;
    }

    private Text line(DirectionalLayout parent, String label, int size) {
        Text widget = text(label, size, new Color(0xffdddddd));
        widget.setMultipleLine(true);
        parent.addComponent(widget, lineLayout());
        return widget;
    }

    private Text text(String label, int size, Color color) {
        Text widget = new Text(this);
        widget.setText(label);
        widget.setTextSize(px(size));
        widget.setTextColor(color);
        return widget;
    }

    private Button button(DirectionalLayout row, String label, Runnable action) {
        Button button = new Button(this);
        button.setText(label);
        button.setTextSize(px(18));
        button.setTextColor(Color.WHITE);
        button.setFocusable(Component.FOCUS_ENABLE);
        button.setFocusedEffect(true);
        button.setFocusBorderEnable(true);
        button.setPadding(px(16), 0, px(16), 0);
        style(button, false);
        button.setClickedListener(component -> action.run());
        DirectionalLayout.LayoutConfig config = new DirectionalLayout.LayoutConfig(WRAP, px(44));
        config.setMargins(0, 0, px(10), 0);
        row.addComponent(button, config);
        return button;
    }

    private ShapeElement shape(int argb, int radius) {
        ShapeElement element = new ShapeElement();
        element.setRgbColor(RgbColor.fromArgbInt(argb));
        element.setCornerRadius(px(radius));
        return element;
    }

    private void style(Button button, boolean selected) {
        button.setBackground(shape(selected ? 0xff2068d4 : 0xff383c42, 22));
    }

    private void enable(Button button, boolean enabled) {
        button.setEnabled(enabled);
        button.setAlpha(enabled ? 1f : 0.45f);
    }

    private void openPane(DirectionalLayout selected) {
        boolean open = selected.getVisibility() != Component.VISIBLE;
        settingsPane.setVisibility(open && selected == settingsPane ? Component.VISIBLE : Component.HIDE);
        diagnosticsPane.setVisibility(open && selected == diagnosticsPane ? Component.VISIBLE : Component.HIDE);
        style(settingsButton, settingsPane.getVisibility() == Component.VISIBLE);
        style(diagnosticsButton, diagnosticsPane.getVisibility() == Component.VISIBLE);
        refresh();
    }

    private void setPanelVisible(boolean visible) {
        boolean mediaVisible = media.active();
        visible = TvStandby.panelVisible(visible, showingVideo || mediaVisible);
        if (videoLayer != null) videoLayer.setShown(!visible && showingVideo && !mediaVisible);
        panel.setVisibility(visible ? Component.VISIBLE : Component.HIDE);
        // The native surface and the fullscreen Image fallback both count as fullscreen video.
        diagnostics.setFullscreenVideo(showingVideo && !visible && !mediaVisible);
        if (visible && showingVideo && !mediaVisible) repaintLastFrame();
        picture.setFocusable(visible ? Component.FOCUS_DISABLE : Component.FOCUS_ENABLE);
        if (visible) settingsButton.requestFocus();
        else picture.requestFocus();
    }

    private void repaintLastFrame() {
        if (destroyed || closing) return;
        synchronized (codecBufferLock) {
            if (latestFrames != null) {
                if (latestFrames.requestRedraw()) scheduleLatest(decoder, latestFrames);
                return;
            }
        }
        presentation.execute(() -> {
            Runnable render;
            synchronized (codecBufferLock) {
                render = lastRender;
                if (render == null || !pending.compareAndSet(false, true)) return;
            }
            render.run();
        });
    }

    private int presentedFrames() {
        return presented + (videoLayer == null ? 0 : videoLayer.presented());
    }

    private static boolean isRevealKey(int code) {
        return code == KeyEvent.KEY_DPAD_CENTER || code == KeyEvent.KEY_ENTER || code == KeyEvent.KEY_MENU
            || code == KeyEvent.KEY_DPAD_DOWN || code == KeyEvent.KEY_DPAD_UP
            || code == KeyEvent.KEY_DPAD_LEFT || code == KeyEvent.KEY_DPAD_RIGHT;
    }

    @Override public boolean onKeyDown(int code, KeyEvent event) {
        if (code == revealKey) return true;
        if (panel != null && panel.getVisibility() != Component.VISIBLE && isRevealKey(code)) {
            revealKey = code;
            setPanelVisible(true);
            return true;
        }
        if (panel != null && code == KeyEvent.KEY_MENU) {
            revealKey = code;
            openPane(settingsPane);
            settingsButton.requestFocus();
            return true;
        }
        return super.onKeyDown(code, event);
    }

    @Override public boolean onKeyUp(int code, KeyEvent event) {
        if (revealKey == code) {
            revealKey = -1;
            return true;
        }
        return super.onKeyUp(code, event);
    }

    @Override public void onBackPressed() {
        if (panel.getVisibility() != Component.VISIBLE) setPanelVisible(true);
        else if (settingsPane.getVisibility() == Component.VISIBLE) openPane(settingsPane);
        else if (diagnosticsPane.getVisibility() == Component.VISIBLE) openPane(diagnosticsPane);
        else if (showingVideo || media.active()) setPanelVisible(false);
        else super.onBackPressed();
    }

    private void updateSelection() {
        for (Map.Entry<TvDisplayModes.Mode, Button> entry : modeButtons.entrySet()) {
            style(entry.getValue(), entry.getKey() == target);
        }
        pairingButton.setText("连接配对码  " + PAIRING_MODES[pinMode]);
        style(pairingButton, pinMode != 0);
        audioButton.setText(audioEnabled ? "投屏声音  开" : "投屏声音  关");
        style(audioButton, audioEnabled);
        style(fitButton, !fill);
        style(fillButton, fill);
    }

    private static String dimensions(int width, int height) {
        return width + " × " + height;
    }

    private boolean busy() {
        return nativePending || stats.busy || idleStop.pending();
    }

    private boolean canNegotiate() {
        return !closing && readyBridge != null && readyBridge == bridge && !needsProfileRestart() &&
            connections > 0 && videoWidth > 0 && stats.ready && !busy();
    }

    private boolean needsProfileRestart() {
        return starting && runningServiceFps != modes.serviceFps(target);
    }

    private boolean canManagePairing() {
        return starting && !closing && readyBridge != null && readyBridge == bridge &&
            TvStandby.idleForSettings(stats.idleForRestart, stats.clients, connections, showingVideo || media.active()) &&
            !clearRequest.pending() && !idleStop.pending();
    }

    private void refresh() {
        boolean homePane = settingsPane.getVisibility() != Component.VISIBLE &&
            diagnosticsPane.getVisibility() != Component.VISIBLE;
        if (starting && !closing && bridge != null && connections == 0 && !showingVideo && !media.active()) {
            status.setText(TvStandby.discoveryStatus(stats.discoveryState));
        }
        String serviceText = TvStandby.serviceText(stats.serviceName, starting && !closing ? stats.discoveryState : 0,
            connections > 0 || showingVideo || media.active(), homePane);
        if (!serviceText.equals(service.getText())) service.setText(serviceText);
        service.setVisibility(serviceText.isEmpty() ? Component.HIDE : Component.VISIBLE);
        enable(pairingButton, !starting ? !clearRequest.pending() : canManagePairing());
        enable(hidePanelButton, showingVideo || media.active());
        metrics.setText("连接数 " + connections + "   帧 " + stats.videoFrames + "   解码 " + decoded +
            (pictureWidth > 0 ? "   实际接收 " + dimensions(pictureWidth, pictureHeight) : ""));
        if (settingsPane.getVisibility() == Component.VISIBLE) {
            enable(clearPairingButton, canManagePairing());
            String clearHint = clearRequest.pending() ? "正在清除已配对设备…" :
                !starting || closing ? "请先启动接收器，再清除已配对设备。" :
                !canManagePairing() ? "接收服务空闲时可清除已配对设备。" : "";
            if (starting && runningPinMode != pinMode) clearHint = "新配对设置将在接收服务空闲时生效。";
            String clearText = (clearPairingResult + "  " + clearHint).trim();
            clearPairingInfo.setText(clearText);
            clearPairingInfo.setVisibility(clearText.isEmpty() ? Component.HIDE : Component.VISIBLE);
            resolutionInfo.setText("本机屏幕 " + dimensions(screenWidth, screenHeight) + "   目标 " +
                dimensions(target.width, target.height) + " · 最高 " + target.fps + " fps   本次已请求 " +
                (stats.offeredWidth > 0 ? dimensions(stats.offeredWidth, stats.offeredHeight) : "等待连接"));
            String hint = connections == 0 ? "目标已保存，Mac 连接时生效。" :
                !stats.ready ? "当前连接未提供即时协商通道，可在 Mac 上重新连接以应用目标。" :
                "选择分辨率后会请求 Mac 调整画面，实际尺寸由发送端决定。";
            negotiationInfo.setText(needsProfileRestart() ? "帧率目标已保存，空闲后将按新配置重启接收服务。" +
                (connections > 0 ? "也可选择「重连应用」。" : "") : busy() ? "正在请求 Mac 调整分辨率…" :
                negotiationResult.isEmpty() ? hint : negotiationResult);
            enable(liveButton, canNegotiate());
            enable(reconnectButton, connections > 0 && !closing && !busy());
            for (Button choice : modeButtons.values()) enable(choice, !busy());
        }
        if (diagnosticsPane.getVisibility() == Component.VISIBLE) {
            diagnosticInfo.setText((foreground ? "前台" : "后台") + "   " +
                (connections > 0 ? "会话已连接" : "等待会话") + "   保持亮屏 " +
                (keepOn == null ? "未知" : keepOn ? "开启" : "关闭") + "\n" +
                diagnostics.describeRates(System.nanoTime()) + "   音频包 " + stats.audioFrames +
                "   已呈现 " + presentedFrames() + " 帧\n" +
                "H.264  " + (pictureWidth == 0 ? "等待码流" : dimensions(pictureWidth, pictureHeight)) +
                "   原生协商 " + (!stats.ready ? "未就绪" : busy() ? "处理中" : "就绪") +
                (decoderLowLatencyRequested == null ? "" : Boolean.TRUE.equals(decoderLowLatencyRequested)
                    ? "   已请求低延迟解码" : "   已回退普通解码"));
            recentEvents.setText(diagnostics.recent(3));
        }
    }

    private void selectResolution(TvDisplayModes.Mode mode) {
        if (busy() || mode == target) return;
        if (!saveSetting("投屏分辨率", () -> preferences.putString("resMode", mode.id))) return;
        target = mode;
        if (readyBridge != null && readyBridge == bridge) {
            if (needsProfileRestart()) command(4, 1, runningPinMode != 0 ? 1 : 0);
            else command(1, mode.width, mode.height);
        }
        negotiationResult = "";
        diagnostics.event("目标已保存 " + dimensions(mode.width, mode.height));
        if (canNegotiate()) negotiate();
        updateSelection();
        refresh();
    }

    private void negotiate() {
        if (!canNegotiate()) return;
        nativePending = true;
        negotiationResult = "";
        diagnostics.event("请求原生协商 " + dimensions(target.width, target.height));
        command(2, target.width, target.height);
        refresh();
    }

    private void confirmReconnect() {
        if (connections <= 0 || closing || busy()) return;
        final Socket client = bridge;
        CommonDialog dialog = new CommonDialog(this);
        dialog.setTitleText("断开并应用分辨率？");
        dialog.setContentText("目标 " + dimensions(target.width, target.height) +
            "。当前投屏将断开，请在 Mac 上重新选择此电视。");
        dialog.setButton(IDialog.BUTTON1, "取消", (d, n) -> d.destroy());
        dialog.setButton(IDialog.BUTTON2, "断开并应用", (d, n) -> {
            d.destroy();
            if (bridge == client && connections > 0 && !closing && !busy()) {
                restartRequested = true;
                diagnostics.event("已确认断开并应用分辨率");
                stopFromPanel();
            }
        });
        dialog.show();
    }

    private void choosePairing() {
        ListDialog dialog = new ListDialog(this, ListDialog.SINGLE);
        dialog.setTitleText("连接配对码");
        dialog.setSingleSelectItems(PAIRING_MODES, pinMode);
        dialog.setOnSingleSelectListener((d, index) -> {
            d.destroy();
            if (index >= 0 && index < PAIRING_MODES.length && index != pinMode) setPairingMode(index);
        });
        dialog.show();
    }

    private void confirmClearPairing() {
        if (!canManagePairing()) return;
        final Socket client = readyBridge;
        CommonDialog dialog = new CommonDialog(this);
        dialog.setTitleText("清除已配对设备？");
        dialog.setContentText("将移除这台电视记住的所有发送设备。使用「首次连接输码」时，设备下次连接需重新输入配对码。");
        dialog.setButton(IDialog.BUTTON1, "取消", (d, n) -> d.destroy());
        dialog.setButton(IDialog.BUTTON2, "清除", (d, n) -> {
            d.destroy();
            if (client != readyBridge || !canManagePairing()) {
                clearPairingResult = "接收状态已改变，请在接收器空闲时重试。";
                refresh();
                return;
            }
            int request = clearRequest.begin();
            clearPairingResult = "";
            command(5, request, 0);
            getUITaskDispatcher().delayDispatch(() -> finishClearPairing(request, -1), 5000);
            refresh();
        });
        dialog.show();
    }

    private void finishClearPairing(int request, int result) {
        if (destroyed) return;
        TvControlRequest.Result outcome = clearRequest.finish(request, result);
        if (outcome == null) return;
        if (outcome == TvControlRequest.Result.SUCCESS) clearPairingResult = "已清除所有已配对设备。";
        else if (outcome == TvControlRequest.Result.REFUSED) clearPairingResult = "清除失败，请在接收器空闲时检查存储后重试。";
        else clearPairingResult = "未收到接收器确认，请稍后重试。";
        diagnostics.event(clearPairingResult);
        refresh();
    }

    private void setPairingMode(int next) {
        if (clearRequest.pending() || (starting && !canManagePairing())) return;
        if (!saveSetting("配对设置", () -> preferences.putInt("pinMode", next))) return;
        pinMode = next;
        updateSelection();
        if (starting) command(4, 1, runningPinMode != 0 ? 1 : 0);
        refresh();
    }

    private void showPairingCode(String code) {
        if (!code.isEmpty() && panel.getVisibility() != Component.VISIBLE) setPanelVisible(true);
        pairingCode.setText(code.isEmpty() ? "" : "AirPlay 配对码  " + code + "    请在投屏设备上输入");
        pairingCode.setVisibility(code.isEmpty() ? Component.HIDE : Component.VISIBLE);
    }

    private void toggleAudio() {
        boolean next = !audioEnabled;
        if (!saveSetting("投屏声音", () -> preferences.putBoolean("audioEnabled", next))) return;
        audioEnabled = next;
        media.setMuted(!next);
        audio.setEnabled(audioEnabled);
        command(3, audioEnabled ? 1 : 0, 0);
        diagnostics.event(audioEnabled ? "已开启投屏声音" : "电视已静音");
        updateSelection();
    }

    private void changeFit(boolean crop) {
        if (crop == fill || !saveSetting("画面适配", () -> preferences.putBoolean("fillScreen", crop))) return;
        fill = crop;
        picture.setScaleMode(crop ? Image.ScaleMode.CLIP_CENTER : Image.ScaleMode.ZOOM_CENTER);
        updateSelection();
    }

    private synchronized boolean saveSetting(String label, Runnable update) {
        boolean saved = settings.save(() -> {
            update.run();
            return preferences.flushSync();
        }, this::reloadPreferences);
        if (!saved) {
            CommonDialog warning = new CommonDialog(this);
            warning.setTitleText("无法保存" + label);
            warning.setContentText("请检查设备存储后重试。");
            warning.setButton(IDialog.BUTTON1, "关闭", (dialog, index) -> dialog.destroy());
            warning.show();
        }
        return saved;
    }

    private void reloadPreferences() {
        DatabaseHelper database = new DatabaseHelper(this);
        database.removePreferencesFromCache(SETTINGS_FILE);
        preferences = java.util.Objects.requireNonNull(database.getPreferences(SETTINGS_FILE));
    }

    private void retryResources() {
        diagnostics.event("重试会话资源");
        syncScreenOn();
        if (!starting) startReceiver();
        else if (!closing) {
            audio.flush();
            audio.setEnabled(audioEnabled);
            command(3, audioEnabled ? 1 : 0, 0);
            command(4, 0, 0);
        }
        refresh();
    }

    private void showEvents() {
        CommonDialog dialog = new CommonDialog(this);
        dialog.setTitleText("最近事件");
        ScrollView scroll = new ScrollView(this);
        scroll.setHeight(px(336));
        Text history = text(diagnostics.recent(80), 16, Color.WHITE);
        history.setBackground(shape(0xff17191e, 0));
        history.setPadding(px(14), px(12), px(14), px(12));
        history.setMultipleLine(true);
        scroll.addComponent(history, new StackLayout.LayoutConfig(MATCH, WRAP));
        dialog.setContentCustomComponent(scroll);
        dialog.setButton(IDialog.BUTTON1, "关闭", (d, n) -> d.destroy());
        dialog.show();
    }

    private void exportReport() {
        if (exporting) return;
        Map<String, Object> data = new LinkedHashMap<>();
        data.put("running", starting && !closing);
        data.put("foreground", foreground);
        data.put("keepScreenOn", keepOn);
        data.put("connections", connections);
        data.put("screenWidth", screenWidth);
        data.put("screenHeight", screenHeight);
        data.put("requestedWidth", target.width);
        data.put("requestedHeight", target.height);
        data.put("targetFps", target.fps);
        data.put("nativeSession", stats.session);
        data.put("advertisedTargetWidth", stats.requestedWidth);
        data.put("advertisedTargetHeight", stats.requestedHeight);
        data.put("offeredWidth", stats.offeredWidth);
        data.put("offeredHeight", stats.offeredHeight);
        data.put("receivedWidth", pictureWidth);
        data.put("receivedHeight", pictureHeight);
        data.put("videoFrames", stats.videoFrames);
        data.put("decodedFrames", decoded);
        data.put("decoderLowLatencyRequested", decoderLowLatencyRequested);
        data.put("presentedFrames", presentedFrames());
        TvLatestFrames queue = latestFrames;
        if (queue != null) {
            long[] counts = queue.counts();
            data.put("latestFramesReceived", counts[0]);
            data.put("latestFramesReplaced", counts[1]);
        }
        data.put("nativeLayerFrames", videoLayer == null ? 0 : videoLayer.presented());
        data.put("presentationPath", pixels.presentationPath());
        data.put("audioFrames", stats.audioFrames);
        data.put("audioEnabled", audioEnabled);
        data.put("nativeReady", stats.ready);
        data.put("nativeBusy", busy());
        data.put("nativeStatus", stats.status);
        Map<String, Object> report = diagnostics.report(data, System.nanoTime());
        exporting = true;
        enable(exportButton, false);
        new Thread(() -> {
            String result;
            try {
                result = "已保存至 " + TvDiagnosticExport.save(this, report);
            } catch (Exception | LinkageError error) {
                result = "保存失败，请检查存储空间后重试。";
            }
            String message = result;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (destroyed) return;
                exporting = false;
                enable(exportButton, true);
                CommonDialog dialog = new CommonDialog(this);
                dialog.setTitleText("脱敏诊断报告");
                dialog.setContentText(message);
                dialog.setButton(IDialog.BUTTON1, "关闭", (d, n) -> d.destroy());
                dialog.show();
            });
        }, "FlowCast-export").start();
    }

    private void command(int code, int first, int second) {
        sendCommand(ByteBuffer.allocate(12).putInt(code).putInt(first).putInt(second).array());
    }

    private void sendCommand(byte[] message) {
        Socket client = bridge;
        if (client == null || closing || destroyed) return;
        commands.execute(() -> {
            if (client != bridge || closing) return;
            try {
                client.getOutputStream().write(message);
            } catch (IOException error) {
                try { client.close(); } catch (IOException ignored) {}
            }
        });
    }

    private void pollStats(Socket client) {
        if (client != bridge || closing || destroyed) return;
        if (diagnosticsPane.getVisibility() == Component.VISIBLE) refresh(); // Expire rates even if the bridge stalls.
        media.report();
        command(7, 0, 0);
        command(4, 1, runningPinMode != 0 ? 1 : 0); // Include the service name and any current PIN.
        getUITaskDispatcher().delayDispatch(() -> pollStats(client), 1000);
    }

    private void startReceiver() {
        if (starting || destroyed) return;
        starting = true;
        closing = false;
        connections = decoded = 0;
        stats = new Stats();
        nativePending = false;
        negotiationResult = "";
        TvDisplayModes.Mode initial = target;
        int serviceFps = modes.serviceFps(initial);
        runningServiceFps = serviceFps;
        int initialPinMode = pinMode;
        runningPinMode = initialPinMode;
        audio.setEnabled(audioEnabled);
        diagnostics.event("启动接收");
        refresh();
        enable(startButton, false);
        enable(stopButton, true);
        status.setText("正在启动");
        new Thread(() -> receive(initial, serviceFps, initialPinMode), "FlowCast-receiver").start();
    }

    private synchronized String receiverId() throws IOException {
        if (!settings.recover(this::reloadPreferences)) throw new IOException("无法读取接收器标识");
        String id = preferences.getString("deviceId", "");
        if (!id.isEmpty()) return id;
        byte[] bytes = new byte[6];
        new SecureRandom().nextBytes(bytes);
        bytes[0] = (byte) ((bytes[0] & 0xfc) | 0x02);
        String created = String.format(Locale.ROOT, "%02x:%02x:%02x:%02x:%02x:%02x",
                           bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
        if (!settings.save(() -> preferences.putString("deviceId", created).flushSync(), this::reloadPreferences)) {
            throw new IOException("无法保存接收器标识");
        }
        return created;
    }

    private File executable() throws IOException {
        File directory = new File(getBundleCodePath());
        if (!directory.isDirectory()) directory = directory.getParentFile();
        for (int depth = 0; directory != null && depth < 2; depth++, directory = directory.getParentFile()) {
            for (String lib : new String[] {"lib/arm64", "libs/arm64-v8a", "lib/arm64-v8a"}) {
                File binary = new File(new File(directory, lib), "libflowcast_live.so");
                if (binary.canExecute()) return binary;
            }
        }
        throw new IOException("找不到接收器");
    }

    private void receive(TvDisplayModes.Mode initial, int serviceFps, int initialPinMode) {
        String result = "已停止";
        try (ServerSocket server = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))) {
            listener = server;
            server.setSoTimeout(10_000);
            if (closing) return;
            File key = new File(getFilesDir(), "receiver.pem");
            final String nameSetting = TvDeviceName.currentSetting();
            ProcessBuilder builder = new ProcessBuilder(executable().getAbsolutePath(),
                Integer.toString(server.getLocalPort()), key.getAbsolutePath(), TvDeviceName.read(this, nameSetting), receiverId(),
                Integer.toString(initial.width), Integer.toString(initial.height), audioEnabled ? "1" : "0",
                Integer.toString(serviceFps), Integer.toString(initialPinMode));
            builder.redirectErrorStream(true).redirectOutput(new File(getCacheDir(), "receiver.log"));
            core = builder.start();
            if (closing) return;
            try (Socket client = server.accept();
                 DataInputStream input = new DataInputStream(new BufferedInputStream(client.getInputStream(), 262144))) {
                if (closing) return;
                bridge = client;
                if (closing) return;
                client.setSoTimeout(10_000);
                int port = input.readInt();
                int length = input.readInt();
                if (port <= 0 || length <= 0 || length > 63) throw new IOException("无效的接收器状态");
                // The launch handshake includes the configured name, even when offline.
                // Only the stats reply carries a confirmed publication.
                input.readFully(new byte[length]);
                client.setSoTimeout(0);
                getUITaskDispatcher().asyncDispatch(() -> {
                    if (closing || destroyed) return;
                    if (bridge != client) return;
                    readyBridge = client;
                    diagnostics.event("接收器就绪");
                    refresh();
                    stopButton.requestFocus();
                    if (!needsProfileRestart()) command(1, target.width, target.height);
                    command(3, audioEnabled ? 1 : 0, 0);
                    pollStats(client);
                });
                TvMediaState.ImageTransfer photos = new TvMediaState.ImageTransfer();
                TvMediaState.ImageTransfer covers = new TvMediaState.ImageTransfer();
                while (!closing) readPacket(input, nameSetting, photos, covers);
            }
        } catch (Exception error) {
            if (!closing) {
                String message = error.getMessage();
                result = "接收失败  " + (message != null ? message : error.getClass().getSimpleName());
            }
        } finally {
            stopReceiver();
            bridge = null;
            receivedMedia = new TvMediaState();
            listener = null;
            releaseDecoder();
            audio.close();
            Process worker = core;
            core = null;
            if (worker != null) {
                try {
                    if (!worker.waitFor(750, TimeUnit.MILLISECONDS)) worker.destroy();
                } catch (InterruptedException interrupted) {
                    worker.destroy();
                    Thread.currentThread().interrupt();
                }
            }
            String finished = result;
            getUITaskDispatcher().asyncDispatch(() -> {
                starting = false;
                readyBridge = null;
                idleStop = new TvControlRequest();
                if (destroyed) return;
                media.clear();
                showPairingCode("");
                diagnostics.resetRates();
                connections = decoded = videoWidth = videoHeight = 0;
                stats = new Stats();
                nativePending = false;
                diagnostics.event(finished.equals("已停止") ? "接收已停止" : "接收失败");
                syncScreenOn();
                clearPicture();
                status.setText(finished);
                enable(startButton, true);
                enable(stopButton, false);
                startButton.requestFocus();
                if (restartRequested) {
                    restartRequested = false;
                    startReceiver();
                }
            });
        }
    }

    private void readPacket(DataInputStream input, String nameSetting, TvMediaState.ImageTransfer photos,
                            TvMediaState.ImageTransfer covers) throws IOException {
        int length = input.readInt();
        int width = input.readInt();
        int height = input.readInt();
        long timestamp = input.readLong();
        if (length == -9 || length == -10) {
            (length == -9 ? photos : covers).read(input, timestamp, width, height);
            return;
        }
        if (length == -8) {
            TvMediaState.Artwork photo = photos.take();
            TvMediaState.Artwork cover = covers.take();
            TvMediaState next = TvMediaState.read(input, width == 1, photo != null ? photo : receivedMedia.photo,
                cover != null ? cover : receivedMedia.cover);
            receivedMedia = next;
            Socket client = bridge;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (destroyed || closing || client != bridge || next != receivedMedia) return;
                boolean previouslyActive = media.active();
                if (next.active() && showingVideo) clearPicture();
                media.apply(next);
                if (next.active()) {
                    status.setText(next.videoId != 0 ? "正在播放视频" : next.photo != null ? "正在显示照片" : "正在播放音乐");
                    if (!previouslyActive && settingsPane.getVisibility() != Component.VISIBLE &&
                        diagnosticsPane.getVisibility() != Component.VISIBLE) setPanelVisible(false);
                } else if (previouslyActive) {
                    status.setText(connections > 0 ? "发送端已连接" : "等待连接");
                    setPanelVisible(true);
                    repaintLastFrame();
                }
                syncScreenOn();
                refresh();
            });
            return;
        }
        if (length == -1) {
            Stats snapshot = Stats.read(input);
            snapshot.discoveryState = width;
            snapshot.idleForRestart = height == 1;
            snapshot.session = timestamp; // Unsigned 32-bit generation carried in the 64-bit header.
            // Timestamp and read all counters at receipt. Queued UI work can run much later.
            long period = diagnostics.fullscreenPeriod();
            long sampleTime = System.nanoTime();
            int sampleDecoderGeneration = decoderGeneration;
            int sampleDecoded = decoded;
            int samplePresented = presentedFrames();
            long sampleFullscreen = period == diagnostics.fullscreenPeriod() ? period : 0;
            Socket client = bridge;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (destroyed || closing || bridge != client) return;
                if (snapshot.completedId > 0 && snapshot.completedId != stats.completedId) {
                    negotiationResult = snapshot.status == 200 ? "Mac 已响应，实际尺寸以接收码流为准。" :
                        "即时协商未完成，目标已保存，可稍后重试。";
                    diagnostics.event(negotiationResult);
                }
                if (!idleStop.pending() && !clearRequest.pending() &&
                    TvStandby.idleForSettings(snapshot.idleForRestart, snapshot.clients, connections, showingVideo || media.active())) {
                    // Compare the setting captured at launch, independent of any mDNS collision suffix.
                    boolean nameChanged = !nameSetting.equals(TvDeviceName.currentSetting());
                    if (needsProfileRestart() || runningPinMode != pinMode || nameChanged) {
                        // A sender can open a connection after this snapshot. The core checks again
                        // and stops accepting senders atomically before acknowledging.
                        command(6, idleStop.begin(), 0);
                    }
                }
                stats = snapshot;
                if (connections != snapshot.clients) {
                    connections = snapshot.clients;
                    syncScreenOn();
                }
                diagnostics.sample(snapshot.clients, snapshot.session, sampleDecoderGeneration, snapshot.videoFrames,
                    sampleDecoded, samplePresented, sampleFullscreen, sampleTime);
                refresh();
            });
            return;
        }
        if (length == -2) {
            if (width <= 0 || width > 16384 || (timestamp != 1 && timestamp != 2)) {
                throw new IOException("音频数据无效");
            }
            byte[] pcm = new byte[width];
            input.readFully(pcm);
            audio.push(pcm, height, (int) timestamp);
            return;
        }
        if (length == -3) {
            audio.flush();
            return;
        }
        if (length == -5) {
            String code = TvPairing.readCode(input, width);
            Socket client = bridge;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (runningPinMode != 0 && !closing && !destroyed && client == bridge) {
                    if (!code.isEmpty()) stats.idleForRestart = false;
                    showPairingCode(code);
                }
            });
            return;
        }
        if (length == -6) {
            getUITaskDispatcher().asyncDispatch(() -> finishClearPairing(width, timestamp == 0 ? height : -1));
            return;
        }
        if (length == -7) {
            Socket client = bridge;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (destroyed || closing || client != readyBridge) return;
                TvControlRequest.Result outcome = idleStop.finish(width, timestamp == 0 ? height : -1);
                if (outcome == TvControlRequest.Result.SUCCESS) {
                    restartRequested = true;
                    diagnostics.event("接收器已空闲，应用新设置");
                    stopFromPanel();
                } else if (outcome != null) {
                    stats.idleForRestart = false;
                    refresh();
                }
            });
            return;
        }
        if (length == -4) {
            Socket client = bridge;
            getUITaskDispatcher().asyncDispatch(() -> {
                if (closing || destroyed || client != bridge) return;
                nativePending = false;
                if (width == 0) stats.busy = true;
                else {
                    negotiationResult = "即时协商暂不可用，目标已保存，可稍后重试。";
                    diagnostics.event(negotiationResult);
                }
                refresh();
            });
            return;
        }
        long timeUs = timestamp / 1000;
        if (length == 0) {
            if (width == 0) {
                releaseDecoder();
                audio.flush();
                decoded = videoWidth = videoHeight = 0;
            }
            getUITaskDispatcher().asyncDispatch(() -> {
                if (closing || destroyed) return;
                if (width == 0 || connections == 0) diagnostics.resetRates();
                connections = width;
                diagnostics.event(width == 0 ? "会话已断开" : "发送端已连接");
                syncScreenOn();
                if (width == 0) {
                    nativePending = false;
                    negotiationResult = "";
                    stats = new Stats();
                    if (!media.active()) clearPicture();
                } else if (!showingVideo && !media.active()) {
                    status.setText("发送端已连接");
                }
                refresh();
            });
            return;
        }
        if (length < 0 || length > MAX_PACKET) throw new IOException("视频数据大小无效");
        byte[] data = new byte[length];
        input.readFully(data);
        if (decoder == null || videoWidth != width || videoHeight != height) {
            byte[] sps = parameterSet(data, 7);
            byte[] pps = parameterSet(data, 8);
            if (sps == null || pps == null) return;
            releaseDecoder();
            Codec next = startAvcDecoder(width, height, sps, pps, true);
            boolean lowLatency = next != null;
            if (!lowLatency) next = startAvcDecoder(width, height, sps, pps, false);
            if (next == null) throw new IOException("无法启动 H.264 解码器");
            decoderLowLatencyRequested = lowLatency;
            decoder = next;
            decoderGeneration++;
            videoWidth = width;
            videoHeight = height;
        }

        ByteBuffer buffer = decoder.getAvailableBuffer(100_000L);
        if (buffer == null) return;
        buffer.clear();
        if (buffer.remaining() < length) throw new IOException("解码缓冲区不足");
        buffer.put(data);
        buffer.flip();
        BufferInfo info = new BufferInfo();
        info.setInfo(0, length, timeUs, 0);
        if (!decoder.writeBuffer(buffer, info)) throw new IOException("无法提交视频帧");
    }

    private Codec startAvcDecoder(int width, int height, byte[] sps, byte[] pps, boolean lowLatency) {
        Codec candidate = null;
        boolean started = false;
        try {
            candidate = Codec.createDecoder();
            if (candidate == null) return null;
            Format format = new Format();
            format.putStringValue(Format.MIME, Format.VIDEO_AVC);
            format.putIntValue(Format.WIDTH, width);
            format.putIntValue(Format.HEIGHT, height);
            format.setObjectFormat("csd-0", ByteBuffer.wrap(sps));
            format.setObjectFormat("csd-1", ByteBuffer.wrap(pps));
            if (lowLatency) format.putIntValue("low-latency", 1);
            // Publish the candidate only after start succeeds. Callbacks from
            // a rejected configuration then fail DecoderOutput's identity check.
            started = candidate.setCodecFormat(format) &&
                candidate.registerCodecListener(new DecoderOutput(candidate)) && candidate.start();
            return started ? candidate : null;
        } catch (RuntimeException rejected) {
            return null;
        } finally {
            if (candidate != null && !started) {
                try { candidate.release(); } catch (RuntimeException ignored) {}
            }
        }
    }

    private static int nalStart(byte[] data, int offset) {
        for (int i = offset; i + 4 <= data.length; i++) {
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) return i;
        }
        return data.length;
    }

    private static byte[] parameterSet(byte[] data, int type) {
        for (int i = nalStart(data, 0); i + 4 < data.length;) {
            int next = nalStart(data, i + 4);
            if ((data[i + 4] & 31) == type) return Arrays.copyOfRange(data, i, next);
            i = next;
        }
        return null;
    }

    private boolean isCurrent(Codec source) {
        return !destroyed && !closing && decoder == source;
    }

    // Each callback belongs to the decoder on which it was registered. A late
    // callback after a resolution change must never touch the replacement codec.
    private final class DecoderOutput implements Codec.ICodecListener {
        private final Codec source;

        DecoderOutput(Codec source) {
            this.source = source;
        }

        @Override public void onReadBuffer(ByteBuffer buffer, BufferInfo info, int track) {
            synchronized (codecBufferLock) {
                if (buffer == null || !isCurrent(source)) return;
                decoded++;
                if ((long) videoWidth * videoHeight > 1920L * 1080 && pending.get()) return;
                boolean ownsSlot = false;
                try {
                    Format format = source.getBufferFormat(buffer);
                    int width = format.getIntValue(Format.WIDTH);
                    int height = format.getIntValue(Format.HEIGHT);
                    int stride = format.hasKey("stride") ? format.getIntValue("stride") : width;
                    int rows = format.hasKey("slice-height") ? format.getIntValue("slice-height") : height;
                    if (format.getIntValue("color-format") != NV12) {
                        throw new IOException("电视解码器输出格式不受支持");
                    }
                    ByteBuffer range = TvPixels.decodedRange(buffer, width, height, stride, rows);
                    if ((long) width * height <= 1920L * 1080) {
                        if (latestFrames == null) latestFrames = new TvLatestFrames();
                        if (latestFrames.offer(range, width, height, stride, rows)) scheduleLatest(source, latestFrames);
                        return;
                    }
                    if (latestFrames != null) {
                        latestFrames.close();
                        latestFrames = null;
                    }
                    ownsSlot = pending.compareAndSet(false, true);
                    if (!ownsSlot) return;
                    ByteBuffer owned = pixels.copyDecodedFrame(range);
                    lastRender = () -> {
                        try { convertFrame(source, owned, width, height, stride, rows); }
                        finally { pending.set(false); }
                    };
                    presentation.execute(lastRender);
                } catch (Exception error) {
                    if (ownsSlot) pending.set(false);
                    reportFrameError(source, error.getMessage());
                }
            }
        }

        @Override public void onError(int type, int code, int details) {
            reportFrameError(source, "视频解码失败  " + code);
        }
    }

    private void reportFrameError(Codec source, String message) {
        if (!isCurrent(source)) return;
        getUITaskDispatcher().asyncDispatch(() -> {
            if (isCurrent(source)) status.setText(message);
        });
    }

    private void scheduleLatest(Codec source, TvLatestFrames queue) {
        presentation.execute(() -> {
            TvLatestFrames.Frame frame;
            while ((frame = queue.take()) != null) {
                if (!isCurrent(source)) {
                    queue.close();
                    return;
                }
                convertFrame(source, frame.data, frame.width, frame.height, frame.stride, frame.rows);
            }
        });
    }

    private void convertFrame(Codec source, ByteBuffer owned, int width, int height, int stride, int rows) {
        try {
            if (!isCurrent(source)) return;
            if (videoLayer != null && videoLayer.draw(owned, width, height, stride, rows, fill)) {
                if (isCurrent(source)) {
                    pictureWidth = width;
                    pictureHeight = height;
                }
                return;
            }
            PixelMap image = pixels.toPixelMap(owned, width, height, stride, rows, screenWidth, screenHeight);
            Frame next = new Frame(source, image, width, height);
            Frame skipped = readyPicture.getAndSet(next);
            if (skipped != null) skipped.image.release();
            if (!isCurrent(source)) {
                if (readyPicture.compareAndSet(next, null)) image.release();
                return;
            }
            scheduleDraw();
        } catch (Exception error) {
            reportFrameError(source, error.getMessage());
        }
    }

    private void scheduleDraw() {
        if (!drawScheduled.compareAndSet(false, true)) return;
        try {
            getUITaskDispatcher().asyncDispatch(this::presentFrame);
        } catch (RuntimeException error) {
            drawScheduled.set(false);
            releaseReadyPicture();
            throw error;
        }
    }

    private void releaseReadyPicture() {
        Frame orphan = readyPicture.getAndSet(null);
        if (orphan != null) orphan.image.release();
    }

    private void presentFrame() {
        Frame frame = readyPicture.getAndSet(null);
        PixelMap next = frame == null ? null : frame.image;
        try {
            if (frame == null || !isCurrent(frame.source) || media.active()) return;
            picture.setPixelMap(next);
            PixelMap previous = displayed;
            displayed = next;
            next = null; // The Image now owns this map until the next frame or teardown.
            if (previous != null) previous.release();
            pictureWidth = frame.width;
            pictureHeight = frame.height;
            if (!showingVideo) {
                showingVideo = true;
                status.setText("正在投屏");
                refresh();
                if (settingsPane.getVisibility() != Component.VISIBLE &&
                    diagnosticsPane.getVisibility() != Component.VISIBLE) setPanelVisible(false);
            }
            presented++;
        } finally {
            if (next != null) next.release();
            drawScheduled.set(false);
            if (readyPicture.get() != null && !destroyed) scheduleDraw();
        }
    }

    private void clearPicture() {
        if (showingVideo && panel.getVisibility() != Component.VISIBLE) {
            // A hidden settings pane from the last session must not keep the
            // next session on the slower composited menu path.
            settingsPane.setVisibility(Component.HIDE);
            diagnosticsPane.setVisibility(Component.HIDE);
            style(settingsButton, false);
            style(diagnosticsButton, false);
        }
        if (displayed != null) {
            picture.setPixelMap((PixelMap) null);
            displayed.release();
            displayed = null;
        }
        showingVideo = false;
        presented = 0;
        if (videoLayer != null) videoLayer.resetCount();
        pictureWidth = pictureHeight = 0;
        refresh();
        setPanelVisible(true);
    }

    private void releaseDecoder() {
        Codec old;
        synchronized (codecBufferLock) {
            old = decoder;
            decoder = null;
            decoderLowLatencyRequested = null;
            lastRender = null;
            if (latestFrames != null) latestFrames.close();
            latestFrames = null;
        }
        if (old != null) {
            try { old.stop(); } finally { old.release(); }
        }
    }

    private void stopFromPanel() {
        if (!starting || closing) return;
        media.clear();
        showPairingCode("");
        diagnostics.resetRates();
        status.setText("正在停止");
        enable(stopButton, false);
        stopReceiver();
        refresh();
        syncScreenOn();
    }

    private void stopReceiver() {
        closing = true;
        try {
            Socket client = bridge;
            if (client != null) client.close();
        } catch (IOException ignored) {}
        try {
            ServerSocket server = listener;
            if (server != null) server.close();
        } catch (IOException ignored) {}
        // Closing the bridge normally lets the core send mDNS goodbye packets.
    }

    @Override public void onStop() {
        destroyed = true;
        restartRequested = false;
        stopReceiver();
        commands.shutdownNow();
        if (media != null) media.close();
        if (videoLayer != null) videoLayer.dispose();
        // Let an in-flight converter finish and discard its result on the destroyed check.
        presentation.shutdown();
        releaseReadyPicture();
        audio.close();
        syncScreenOn();
        if (displayed != null) {
            picture.setPixelMap((PixelMap) null);
            displayed.release();
            displayed = null;
        }
        super.onStop();
    }
}
