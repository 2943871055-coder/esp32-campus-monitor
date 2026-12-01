package com.campus.plug;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.EditText;
import android.text.InputType;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import com.example.liquidglass.GlassMaterial;
import com.example.liquidglass.LiquidGlassView;
import com.example.liquidglass.ScrollEdgeBlurView;

import java.io.InputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * 三页 iOS 风界面：控制 / 公告 / 设置。
 * 通透玻璃 + 黑白自适应 + 非线性动效；定时/倒计时/插座均为乐观更新。
 */
public class MainActivity extends Activity {

    private static final int REQ_IMAGE = 1001;
    private static final int REQ_NOTIF = 1002;
    private static final int MATCH = ViewGroup.LayoutParams.MATCH_PARENT;
    private static final int WRAP = ViewGroup.LayoutParams.WRAP_CONTENT;

    private static final int[] WALLS = {
            R.drawable.w1, R.drawable.w2, R.drawable.w3, R.drawable.w4,
            R.drawable.w5, R.drawable.w6, R.drawable.w7, R.drawable.w8,
    };
    private static final String[] WALL_NAMES = {
            "深青", "午夜蓝", "暮光紫", "雾白", "沙丘金", "深空黑", "松林绿", "玫瑰雾",
    };
    private static final String[] PAGE_TITLES = {"控制", "公告", "设置"};
    private static final int[] TAB_ICONS = {
            R.drawable.ic_tab_control, R.drawable.ic_tab_bell, R.drawable.ic_tab_gear,
    };
    private static final String[] WEEK = {"一", "二", "三", "四", "五", "六", "日"};

    private Prefs prefs;
    private NtfyClient ntfy;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final SimpleDateFormat hhmm = new SimpleDateFormat("HH:mm", Locale.CHINA);

    private Bitmap wallBmp;
    private FrameLayout root;
    private SwipeHost pageHost;
    private ScrollEdgeBlurView frostTop, frostBottom;
    private LiquidGlassView tabBarGlass;
    private long lastFrostAt = 0;
    private Runnable frostJob;
    private Runnable queuedSend;
    private LiquidGlassView topBar;
    private View topScrim;
    private ImageView bg;
    private TextView tvTitle, tvLink;
    private TabBarView tabBar;
    private final ScrollView[] pages = new ScrollView[3];
    private final LinearLayout[] pageCols = new LinearLayout[3];
    private final boolean[] pageShown = new boolean[3];
    private int page = 0;

    private TextView tvMode, tvPlug, tvUpdated, tvPending;
    private LinearLayout schedBox;
    private TextView tvTimer;
    private TextView tvLastCheck, tvIntervalVal, tvAnnStatus, tvUrlStatus;
    private TextView tvUsage, tvWallName, tvSelfTest, tvCrash;
    private Switch swNotify, swGlass;

    private final List<Schedule> slots = new ArrayList<>();
    private int intervalMin = 30;
    private String modeValue = "";
    private String plugValue = "";

    private String pendingCmd = null;
    private long pendingSince = 0;
    private Runnable pendingRollback = null;

    private long timerTarget = 0;
    private boolean timerOn = false;
    private long lastSchedQuery = 0;

    private boolean polling = false;
    private long lastDeviceAt = 0;
    private long appStartMs = 0;
    private int notifId = 10;
    private boolean firstResume = true;
    private boolean glassOn = true;
    private boolean notifyOn = true;

    private static class Schedule {
        int slot, h, m, days;
        boolean on;
    }

    // ------------------------------------------------------------------ 生命周期

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        CrashLog.install(this);
        prefs = new Prefs(this);
        ntfy = new NtfyClient();
        glassOn = prefs.glass();
        notifyOn = prefs.notifyOn();
        intervalMin = prefs.intervalMin();
        blurOn = prefs.blurOn();
        blurLevel = prefs.blurLevel();
        appStartMs = System.currentTimeMillis();

        prepareWallpaper();
        GlassKit.reset(glassOn);
        GlassKit.setFrostDensity(prefs.frost());
        setupWindow();
        buildRoot();
        buildPages();
        bg.setImageBitmap(wallBmp);
        GlassKit.setEnabled(glassOn);
        GlassKit.setBackdrop(bg);
        applySystemBarIcons();

        restoreCachedState();
        createChannel();
        askNotificationPermission();

        ui.postDelayed(new Runnable() {
            @Override public void run() {
                lastSchedQuery = System.currentTimeMillis();
                showPage(prefs.page(), false);
                requestInsets();
                root.invalidate();
            }
        }, 20);

        ui.postDelayed(new Runnable() {
            @Override public void run() {
                publishBackground("STATUS");
            }
        }, 1200);

        ui.postDelayed(poller, 500);
        ui.postDelayed(timerTicker, 1000);
    }

    @Override protected void onResume() {
        super.onResume();
        if (!firstResume) {
            ui.post(poller);
            ui.post(timerTicker);
        }
        firstResume = false;
    }

    @Override protected void onPause() {
        super.onPause();
        ui.removeCallbacks(poller);
        ui.removeCallbacks(timerTicker);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        ui.removeCallbacksAndMessages(null);
    }

    @Override public void onBackPressed() {
        if (Sheet.closeTop(this)) return;
        super.onBackPressed();
    }

    private void requestInsets() {
        if (root != null) root.requestApplyInsets();
    }

    private void setupWindow() {
        Window w = getWindow();
        w.setStatusBarColor(Color.TRANSPARENT);
        w.setNavigationBarColor(Color.TRANSPARENT);
        if (Build.VERSION.SDK_INT >= 30) w.setDecorFitsSystemWindows(false);
    }

    private void applySystemBarIcons() {
        if (Build.VERSION.SDK_INT >= 30) {
            android.view.WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                int mask = android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                        | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
                c.setSystemBarsAppearance(Look.isLight() ? mask : 0, mask);
            }
        }
    }

    private int dp(int v) { return Ui.dp(this, v); }

    // ------------------------------------------------------------------ 壁纸与主题

    private void prepareWallpaper() {
        int w = getResources().getDisplayMetrics().widthPixels;
        int h = getResources().getDisplayMetrics().heightPixels;
        if (w <= 0) w = 1080;
        if (h <= 0) h = 1920;
        wallBmp = buildWallpaper(w, h);
        Look.computeFrom(wallBmp);
        Ui.applyTheme();
        Adaptive.prepare(wallBmp, w, h);   // 建局部亮度网格，供每个卡片选黑白字
    }

    private Bitmap buildWallpaper(int w, int h) {
        String uri = prefs.wallUri();
        Bitmap src = null;
        if (!uri.isEmpty()) src = decodeSampled(Uri.parse(uri), w, h);
        if (src == null) {
            int idx = prefs.wallIndex();
            if (idx < 0 || idx >= WALLS.length) idx = 0;
            src = decodeSampledResource(WALLS[idx], w, h);
        }
        if (src == null) {
            Bitmap out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(out);
            c.drawColor(0xFF0B1220);
            return out;
        }
        Bitmap out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(out);
        Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
        float scale = Math.max((float) w / src.getWidth(), (float) h / src.getHeight());
        float dw = src.getWidth() * scale, dh = src.getHeight() * scale;
        Matrix m = new Matrix();
        m.postScale(scale, scale);
        m.postTranslate((w - dw) / 2f, (h - dh) / 2f);
        c.drawBitmap(src, m, p);
        return out;
    }

    private Bitmap decodeSampledResource(int res, int w, int h) {
        try {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeResource(getResources(), res, o);
            int sample = 1;
            while ((o.outWidth / sample) > w * 1.2f || (o.outHeight / sample) > h * 1.2f)
                sample *= 2;
            BitmapFactory.Options o2 = new BitmapFactory.Options();
            o2.inSampleSize = sample;
            return BitmapFactory.decodeResource(getResources(), res, o2);
        } catch (Exception e) {
            return null;
        }
    }

    private Bitmap decodeSampled(Uri u, int w, int h) {
        try {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            InputStream in = getContentResolver().openInputStream(u);
            BitmapFactory.decodeStream(in, null, o);
            if (in != null) in.close();
            int sample = 1;
            while ((o.outWidth / sample) > w * 2 || (o.outHeight / sample) > h * 2) sample *= 2;
            BitmapFactory.Options o2 = new BitmapFactory.Options();
            o2.inSampleSize = sample;
            in = getContentResolver().openInputStream(u);
            Bitmap bm = BitmapFactory.decodeStream(in, null, o2);
            if (in != null) in.close();
            return bm;
        } catch (Exception e) {
            return null;
        }
    }

    // ------------------------------------------------------------------ 根布局

    private void buildRoot() {
        root = new FrameLayout(this);
        root.setClipChildren(false);   // 放开裁剪：玻璃按压放大、卡片阴影都能溢出边界

        bg = new ImageView(this);
        bg.setScaleType(ImageView.ScaleType.CENTER_CROP);
        root.addView(bg, new FrameLayout.LayoutParams(MATCH, MATCH));

        pageHost = new SwipeHost(this);
        pageHost.setClipChildren(false);
        pageHost.setPageCount(3);
        pageHost.setCallback(new SwipeHost.Callback() {
            @Override public float currentOffset() { return pageOffset; }
            @Override public void onGrab() {
                // 手指抓住页面：立刻停掉翻页动画（不落位），从当前位置转为跟手，
                // 否则动画和手势同时写 translationX，两边打架就是"抽"
                stopPageAnim();
            }
            @Override public void onDrag(float off) {
                pageOffset = off;
                applyOffset(off);
                if (tabBar != null) tabBar.followProgress(off);
            }
            @Override public void onSettle(float off, float velocity) {
                draggingPage = false;
                float delta = off - page;
                int target = page;
                // 位移过 18% 或带速度就翻页：轻扫也能翻，不至于"拖不动"
                if (delta > 0.18f || velocity > 900) target = page + 1;
                else if (delta < -0.18f || velocity < -900) target = page - 1;
                target = Math.max(0, Math.min(2, target));
                showPage(target, true);
            }
        });
        root.addView(pageHost, new FrameLayout.LayoutParams(MATCH, MATCH));

        // 栏背后的「上层模糊」：成熟库的渐进模糊条，内容从磨砂底下滚过去时
        // 由库逐帧重采样（RenderNode + RenderEffect），不再是低频快照
        frostTop = new ScrollEdgeBlurView(this);
        frostTop.setEdge(ScrollEdgeBlurView.Edge.TOP);
        frostTop.setMaxBlurRadius(dp(26));
        frostTop.setClickable(false);
        frostTop.setFocusable(false);
        FrameLayout.LayoutParams ftp = new FrameLayout.LayoutParams(MATCH, dp(52));
        ftp.leftMargin = dp(18);
        ftp.rightMargin = dp(18);
        ftp.topMargin = dp(8);
        root.addView(frostTop, ftp);

        frostBottom = new ScrollEdgeBlurView(this);
        frostBottom.setEdge(ScrollEdgeBlurView.Edge.BOTTOM);
        frostBottom.setMaxBlurRadius(dp(36));
        frostBottom.setClickable(false);
        frostBottom.setFocusable(false);
        FrameLayout.LayoutParams fbp = new FrameLayout.LayoutParams(MATCH, dp(72));
        fbp.gravity = Gravity.BOTTOM;
        fbp.leftMargin = dp(18);
        fbp.rightMargin = dp(18);
        fbp.bottomMargin = dp(24);
        root.addView(frostBottom, fbp);

        // 顶部渐变遮罩：内容滚到悬浮栏下面时自然淡出，不会和标题叠字
        topScrim = new View(this);
        android.graphics.drawable.GradientDrawable sg =
                new android.graphics.drawable.GradientDrawable(
                        android.graphics.drawable.GradientDrawable.Orientation.TOP_BOTTOM,
                        new int[]{Look.isLight() ? 0xE6EEF2F6 : 0xE6070B12, 0x00000000});
        topScrim.setBackground(sg);
        topScrim.setClickable(false);
        root.addView(topScrim, new FrameLayout.LayoutParams(MATCH, dp(118)));

        // 悬浮顶栏（真玻璃透镜胶囊）
        float den = getResources().getDisplayMetrics().density;
        topBar = new LiquidGlassView(this);
        topBar.setCornerRadius(26f * den);
        topBar.setBevelWidth(24f * den);
        topBar.setRefractionHeight(40f * den);
        topBar.setDispersionStrength(0.10f);
        topBar.setEnableSensorHighlight(true);
        topBar.setEnableAdaptiveTint(false);
        topBar.setEnableDynamicBackground(true);
        topBar.setEnablePressEffect(false);
        topBar.setCollectFrameStats(false);
        topBar.setMaterial(GlassMaterial.REGULAR);
        topBar.setBlurAmount(0.045f);
        GlassKit.register(topBar);
        Ui.shadow(topBar, 8f, 26f);
        tvTitle = Ui.text(this, "控制", 17, Ui.TEXT, true);
        tvTitle.setShadowLayer(dp(3), 0, dp(1), Look.isLight() ? 0x33FFFFFF : 0x99000000);
        FrameLayout.LayoutParams tlp = new FrameLayout.LayoutParams(WRAP, WRAP);
        tlp.gravity = Gravity.CENTER_VERTICAL;
        tlp.leftMargin = dp(16);
        topBar.addView(tvTitle, tlp);

        tvLink = Ui.text(this, "离线", 12, Ui.RED, true);
        tvLink.setGravity(Gravity.CENTER);
        tvLink.setPadding(dp(12), dp(7), dp(12), dp(7));
        tvLink.setBackground(Ui.chip(this));
        FrameLayout.LayoutParams llp = new FrameLayout.LayoutParams(WRAP, WRAP);
        llp.gravity = Gravity.CENTER_VERTICAL | Gravity.END;
        llp.rightMargin = dp(8);
        topBar.addView(tvLink, llp);

        FrameLayout.LayoutParams tbp = new FrameLayout.LayoutParams(MATCH, dp(52));
        tbp.leftMargin = dp(18);
        tbp.rightMargin = dp(18);
        tbp.topMargin = dp(8);
        root.addView(topBar, tbp);

        // 悬浮底栏：TabBarView 负责画胶囊与图标，底下垫真玻璃透镜
        tabBar = new TabBarView(this);
        tabBarGlass = new LiquidGlassView(this);
        tabBarGlass.setCornerRadius(36f * den);
        tabBarGlass.setBevelWidth(26f * den);
        tabBarGlass.setRefractionHeight(44f * den);
        tabBarGlass.setDispersionStrength(0.10f);
        tabBarGlass.setEnableSensorHighlight(true);
        tabBarGlass.setEnableAdaptiveTint(false);
        tabBarGlass.setEnableDynamicBackground(true);
        tabBarGlass.setEnablePressEffect(false);
        tabBarGlass.setCollectFrameStats(false);
        tabBarGlass.setMaterial(GlassMaterial.REGULAR);
        tabBarGlass.setBlurAmount(0.045f);
        GlassKit.register(tabBarGlass);
        tabBarGlass.addView(tabBar, new FrameLayout.LayoutParams(MATCH, MATCH));
        Ui.shadow(tabBarGlass, 9f, 36f);
        tabBar.setListener(new TabBarView.Listener() {
            @Override public void onSelect(int index) { showPage(index, true); }
            @Override public void onTrack(float offset) {
                // 手指拖水滴：停掉进行中的翻页动画，页面与水滴一起跟手
                if (pageAnim != null || pageSettling) stopPageAnim();
                draggingPage = true;
                pageOffset = offset;
                applyOffset(offset);
            }
        });
        FrameLayout.LayoutParams tbar = new FrameLayout.LayoutParams(MATCH, dp(72));
        tbar.gravity = Gravity.BOTTOM;
        tbar.leftMargin = dp(18);
        tbar.rightMargin = dp(18);
        tbar.bottomMargin = dp(24);
        root.addView(tabBarGlass, tbar);

        root.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                int top = 0, bottom = 0;
                if (Build.VERSION.SDK_INT >= 30) {
                    android.graphics.Insets sb = insets.getInsets(
                            WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                    top = sb.top;
                    bottom = sb.bottom;
                }
                if (topBar != null) {
                    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) topBar.getLayoutParams();
                    lp.topMargin = top + dp(8);
                    topBar.setLayoutParams(lp);
                }
                if (topScrim != null) {
                    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) topScrim.getLayoutParams();
                    lp.height = top + dp(104);
                    topScrim.setLayoutParams(lp);
                }
                if (frostTop != null) {
                    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) frostTop.getLayoutParams();
                    lp.topMargin = top + dp(8);
                    frostTop.setLayoutParams(lp);
                }
                if (frostBottom != null) {
                    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) frostBottom.getLayoutParams();
                    lp.bottomMargin = bottom + dp(18);
                    frostBottom.setLayoutParams(lp);
                }
                if (tabBarGlass != null) {
                    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) tabBarGlass.getLayoutParams();
                    lp.bottomMargin = bottom + dp(18);
                    tabBarGlass.setLayoutParams(lp);
                }
                for (int i = 0; i < 3; i++) {
                    if (pageCols[i] != null) {
                        pageCols[i].setPadding(dp(18), top + dp(72), dp(18), dp(136));
                    }
                }
                return insets;
            }
        });

        setContentView(root);
        root.post(new Runnable() {
            @Override public void run() {
                lastFrostAt = 0;
                scheduleFrost();
                applyLocalTone();
            }
        });
    }

    private LinearLayout newPage() {
        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(true);
        sv.setVerticalScrollBarEnabled(false);
        sv.setClipChildren(false);
        sv.setClipToPadding(false);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setClipChildren(false);
        col.setClipToPadding(false);
        col.setPadding(dp(18), dp(72), dp(18), dp(124));
        sv.addView(col, new ScrollView.LayoutParams(MATCH, WRAP));
        pageHost.addView(sv, new FrameLayout.LayoutParams(MATCH, MATCH));
        int idx = 0;
        for (int i = 0; i < 3; i++) if (pages[i] == null) { idx = i; break; }
        pages[idx] = sv;
        pageCols[idx] = col;
        sv.setVisibility(View.GONE);
        sv.setOnScrollChangeListener(new View.OnScrollChangeListener() {
            @Override public void onScrollChange(View v, int sx, int sy, int ox, int oy) {
                // 卡片随内容滚动，玻璃相对壁纸的采样位置变了：逐帧踢玻璃重画；
                // 文字明暗也随位置即时刷新（Ui.tone 有模式守卫，未翻转时零开销）
                GlassKit.invalidateGroup(col);
                applyLocalTone();
            }
        });
        return col;
    }

    private GlassCard card() {
        GlassCard c = new GlassCard(this);
        c.setPadding(dp(18), dp(16), dp(18), dp(16));
        Ui.shadow(c, 4.5f, 24f);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(MATCH, WRAP);
        lp.bottomMargin = dp(14);
        c.setLayoutParams(lp);
        return c;
    }

    private LinearLayout row() {
        LinearLayout l = new LinearLayout(this);
        l.setClipChildren(false);   // 行内的玻璃按钮按压放大不裁剪
        l.setClipToPadding(false);
        l.setOrientation(LinearLayout.HORIZONTAL);
        l.setGravity(Gravity.CENTER_VERTICAL);
        return l;
    }

    private LinearLayout column() {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        return l;
    }

    private LinearLayout section(int iconRes, String title) {
        LinearLayout r = row();
        r.setPadding(0, 0, 0, dp(10));
        ImageView ic = Ui.icon(this, iconRes, 16, Ui.SUB);
        r.addView(ic, new LinearLayout.LayoutParams(dp(16), dp(16)));
        TextView t = Ui.text(this, title, 13, Ui.SUB, true);
        t.setPadding(dp(7), 0, 0, 0);
        r.addView(t);
        return r;
    }

    // ------------------------------------------------------------------ 三页

    private void buildPages() {
        buildControlPage(newPage());
        buildAnnouncePage(newPage());
        buildSettingsPage(newPage());
    }

    private void buildControlPage(LinearLayout col) {
        GlassCard hero = card();
        LinearLayout top = row();

        LinearLayout left = column();
        left.addView(Ui.text(this, "插座", 13, Ui.SUB, false));
        tvPlug = Ui.text(this, "未知", 34, Ui.GRAY, true);
        tvPlug.setPadding(0, dp(2), 0, 0);
        left.addView(tvPlug);
        top.addView(left, new LinearLayout.LayoutParams(0, WRAP, 1f));

        LinearLayout right = column();
        right.addView(Ui.text(this, "模式", 13, Ui.SUB, false));
        tvMode = Ui.text(this, "未知", 19, Ui.GRAY, true);
        tvMode.setPadding(0, dp(6), 0, 0);
        right.addView(tvMode);
        top.addView(right);
        hero.addView(top);

        tvUpdated = Ui.text(this, "等待同步", 12, Ui.TERTIARY, false);
        tvUpdated.setPadding(0, dp(10), 0, 0);
        hero.addView(tvUpdated);

        tvPending = Ui.text(this, "", 12, Ui.AMBER, false);
        tvPending.setPadding(0, dp(6), 0, 0);
        hero.addView(tvPending);
        col.addView(hero);

        GlassCard actions = card();
        actions.addView(section(R.drawable.ic_tab_control, "控制"));
        List<CommandConfig.Cmd> cmds = CommandConfig.load(this);
        for (int i = 0; i < cmds.size(); i += 2) {
            LinearLayout r = row();
            r.setPadding(0, 0, 0, dp(8));
            r.addView(commandButton(cmds.get(i)), new LinearLayout.LayoutParams(0, WRAP, 1f));
            if (i + 1 < cmds.size()) {
                View gap = new View(this);
                r.addView(gap, new LinearLayout.LayoutParams(dp(8), 1));
                r.addView(commandButton(cmds.get(i + 1)), new LinearLayout.LayoutParams(0, WRAP, 1f));
            } else {
                View gap = new View(this);
                r.addView(gap, new LinearLayout.LayoutParams(0, 1, 1f));
            }
            actions.addView(r);
        }
        col.addView(actions);

        GlassCard sch = card();
        LinearLayout head = row();
        head.addView(section(R.drawable.ic_clock, "定时"), new LinearLayout.LayoutParams(0, WRAP, 1f));
        // 加号同样包一块玻璃透镜，与倒计时的「设置」同语言
        View add = Ui.glassButton(this, "", R.drawable.ic_add, 0, Ui.GREEN, 13,
                new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                        showScheduleSheet(null, v);
                    }
                });
        head.addView(add);
        sch.addView(head);
        schedBox = column();
        sch.addView(schedBox);
        col.addView(sch);

        GlassCard cd = card();
        cd.addView(section(R.drawable.ic_timer, "倒计时"));
        LinearLayout cdRow = row();
        tvTimer = Ui.text(this, "未设置", 15, Ui.SUB, false);
        cdRow.addView(tvTimer, new LinearLayout.LayoutParams(0, WRAP, 1f));
        View set = Ui.glassButton(this, "设置", 0, 0, Ui.TEXT, 13,
                new View.OnClickListener() {
                    @Override public void onClick(View v) { showTimerSheet(v); }
                });
        cdRow.addView(set, new LinearLayout.LayoutParams(WRAP, WRAP));
        View gap = new View(this);
        cdRow.addView(gap, new LinearLayout.LayoutParams(dp(8), 1));
        View cancel = Ui.glassButton(this, "取消", 0, 0, Ui.SUB, 13,
                new View.OnClickListener() {
                    @Override public void onClick(View v) { cancelTimerOptimistic(); }
                });
        cdRow.addView(cancel);
        cd.addView(cdRow);
        col.addView(cd);

        GlassCard maint = card();
        maint.addView(section(R.drawable.ic_trash, "清理"));
        View clearSched = Ui.glassButton(this, "清除所有定时", R.drawable.ic_clock,
                0, Ui.RED, 15, new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        confirmClear("清除所有定时",
                                "设备上的定时会全部删除，此操作不可撤销。", v,
                                new Runnable() {
                                    @Override public void run() { clearAllSchedules(); }
                                });
                    }
                });
        maint.addView(clearSched, new LinearLayout.LayoutParams(MATCH, WRAP));
        View clearTimer = Ui.glassButton(this, "清除所有倒计时", R.drawable.ic_timer,
                0, Ui.RED, 15, new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        confirmClear("清除所有倒计时",
                                "设备上正在跑的倒计时会被取消。", v,
                                new Runnable() {
                                    @Override public void run() { clearAllTimer(); }
                                });
                    }
                });
        LinearLayout.LayoutParams ctlp = new LinearLayout.LayoutParams(MATCH, WRAP);
        ctlp.topMargin = dp(16);   // 两个清理按钮之间留出呼吸间距
        maint.addView(clearTimer, ctlp);
        col.addView(maint);

        renderSchedules();
        updateTimerText();
    }

    private int iconForCmd(String cmd) {
        if ("EOPEN".equals(cmd) || "EOFF".equals(cmd)) return R.drawable.ic_power;
        if ("ETOG".equals(cmd) || "STATUS".equals(cmd)) return R.drawable.ic_refresh;
        if ("WAKE".equals(cmd)) return R.drawable.ic_sun;
        if ("SLEEP".equals(cmd)) return R.drawable.ic_moon;
        return 0;
    }

    private int overlayForKind(String kind) {
        if ("primary".equals(kind)) return Look.accentOverlay();
        if ("danger".equals(kind)) return Look.dangerOverlay();
        return 0;
    }

    private View commandButton(CommandConfig.Cmd c) {
        final CommandConfig.Cmd cc = c;
        return Ui.glassButton(this, c.label, iconForCmd(c.cmd),
                overlayForKind(c.kind), Ui.TEXT, 16,
                new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        if (cc.confirm) { confirmCommand(cc, v); return; }
                        if ("EOPEN".equals(cc.cmd) || "EOFF".equals(cc.cmd)
                                || "ETOG".equals(cc.cmd)) {
                            final String prev = plugValue;
                            if ("EOPEN".equals(cc.cmd)) setPlug("ON");
                            else if ("EOFF".equals(cc.cmd)) setPlug("OFF");
                            else setPlug("ON".equals(plugValue) ? "OFF"
                                        : "OFF".equals(plugValue) ? "ON" : plugValue);
                            send(cc.cmd, tvPending, "正在执行…", new Runnable() {
                                @Override public void run() { setPlug(prev); }
                            });
                        } else {
                            send(cc.cmd, tvPending, "正在发送…", null);
                        }
                    }
                });
    }

    private void buildAnnouncePage(LinearLayout col) {
        GlassCard c = card();
        c.addView(section(R.drawable.ic_tab_bell, "公告监测"));

        LinearLayout lastRow = row();
        lastRow.setPadding(0, dp(8), 0, dp(12));
        lastRow.addView(Ui.text(this, "上次检测", 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        tvLastCheck = Ui.text(this, "暂无记录", 14, Ui.SUB, false);
        lastRow.addView(tvLastCheck);
        c.addView(lastRow);
        c.addView(Ui.divider(this));

        LinearLayout intervalRow = row();
        intervalRow.setPadding(0, dp(16), 0, dp(16));
        ImageView ic = Ui.icon(this, R.drawable.ic_timer, 17, Ui.SUB);
        intervalRow.addView(ic, new LinearLayout.LayoutParams(dp(17), dp(17)));
        TextView label = Ui.text(this, "检测间隔", 15, Ui.TEXT, false);
        label.setPadding(dp(8), 0, 0, 0);
        intervalRow.addView(label, new LinearLayout.LayoutParams(0, WRAP, 1f));
        tvIntervalVal = Ui.text(this, intervalMin + " 分钟", 14, Ui.SUB, false);
        intervalRow.addView(tvIntervalVal);
        intervalRow.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        intervalRow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { showIntervalSheet(v); }
        });
        c.addView(intervalRow);

        View btn = Ui.glassButton(this, "立即检测", R.drawable.ic_refresh,
                Look.accentOverlay(), Ui.TEXT, 16,
                new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        send("CHECK", tvAnnStatus, "正在检测，稍候…", null);
                    }
                });
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(MATCH, WRAP);
        blp.topMargin = dp(10);
        c.addView(btn, blp);

        tvAnnStatus = Ui.text(this, "", 12, Ui.SUB, false);
        tvAnnStatus.setPadding(0, dp(10), 0, 0);
        c.addView(tvAnnStatus);

        TextView hint = Ui.text(this, "休眠时每天 18:00 自动检测教学管理公告", 11, Ui.TERTIARY, false);
        hint.setPadding(0, dp(6), 0, 0);
        c.addView(hint);
        col.addView(c);

        GlassCard uc = card();
        uc.addView(section(R.drawable.ic_stat, "指定文章"));
        EditText et = new EditText(this);
        et.setHint("粘贴教学管理文章链接");
        et.setTextSize(13);
        et.setTextColor(Look.text());
        et.setHintTextColor(Look.tertiary());
        et.setSingleLine(false);
        et.setMinLines(2);
        et.setMaxLines(4);
        et.setHorizontalScrollBarEnabled(false);
        et.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI
                | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        et.setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_DONE
                | android.view.inputmethod.EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        et.setPadding(dp(12), dp(11), dp(12), dp(11));
        android.graphics.drawable.GradientDrawable field =
                new android.graphics.drawable.GradientDrawable();
        field.setColor(Look.chipFill());
        field.setCornerRadius(dp(14));
        field.setStroke(dp(1), Look.chipLine());
        et.setBackground(field);
        uc.addView(et, new LinearLayout.LayoutParams(MATCH, WRAP));

        LinearLayout urlBtns = new LinearLayout(this);
        urlBtns.setClipChildren(false);
        urlBtns.setClipToPadding(false);
        urlBtns.setOrientation(LinearLayout.HORIZONTAL);
        View push = Ui.glassButton(this, "推送", R.drawable.ic_add,
                Look.accentOverlay(), Ui.TEXT, 15, new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        String url = et.getText().toString().trim();
                        if (url.isEmpty()) { toast("先粘贴文章链接"); return; }
                        if (!url.startsWith("http")) { toast("链接需要以 http 开头"); return; }
                        android.view.inputmethod.InputMethodManager imm =
                                (android.view.inputmethod.InputMethodManager)
                                        getSystemService(INPUT_METHOD_SERVICE);
                        if (imm != null) imm.hideSoftInputFromWindow(et.getWindowToken(), 0);
                        send("PUSHURL|" + url, tvUrlStatus,
                                "正在抓取并推送，附件多时需要几分钟…", null, 180000);
                    }
                });
        urlBtns.addView(push, new LinearLayout.LayoutParams(0, WRAP, 1f));
        View paste = Ui.glassButton(this, "粘贴", 0, 0, Ui.SUB, 12,
                new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        try {
                            android.content.ClipboardManager cm =
                                    (android.content.ClipboardManager)
                                            getSystemService(CLIPBOARD_SERVICE);
                            if (cm != null && cm.hasPrimaryClip()
                                    && cm.getPrimaryClip().getItemCount() > 0) {
                                CharSequence cs = cm.getPrimaryClip()
                                        .getItemAt(0).coerceToText(MainActivity.this);
                                if (cs != null) {
                                    et.setText(cs.toString().trim());
                                    et.setSelection(et.getText().length());
                                }
                            } else {
                                toast("剪贴板里没有链接");
                            }
                        } catch (Exception e) {
                            toast("粘贴失败");
                        }
                    }
                });
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(WRAP, WRAP);
        plp.leftMargin = dp(8);
        urlBtns.addView(paste, plp);
        View sample = Ui.glassButton(this, "示例", 0, 0, Ui.SUB, 12,
                new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        et.setText("https://main.campus.edu.cn/news/content.jsp?urltype=news.NewsContentUrl&wbtreeid=1000&wbnewsid=1000");
                        et.setSelection(et.getText().length());
                    }
                });
        LinearLayout.LayoutParams slp2 = new LinearLayout.LayoutParams(WRAP, WRAP);
        slp2.leftMargin = dp(8);
        urlBtns.addView(sample, slp2);
        LinearLayout.LayoutParams ulp = new LinearLayout.LayoutParams(MATCH, WRAP);
        ulp.topMargin = dp(10);
        uc.addView(urlBtns, ulp);

        tvUrlStatus = Ui.text(this, "教务文章会发邮件全文，附件一并带走", 11, Ui.TERTIARY, false);
        tvUrlStatus.setPadding(0, dp(8), 0, 0);
        uc.addView(tvUrlStatus);
        et.clearFocus();
        col.addView(uc, 0);
    }

    private void buildSettingsPage(LinearLayout col) {
        GlassCard dev = card();
        dev.addView(section(R.drawable.ic_wifi, "设备"));
        LinearLayout selfRow = row();
        selfRow.setPadding(0, dp(12), 0, dp(12));
        selfRow.addView(Ui.text(this, "ESP32 自检", 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        selfRow.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        selfRow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                send("SELFTEST", tvSelfTest, "正在自检，约 10 秒…", null);
            }
        });
        dev.addView(selfRow);
        tvSelfTest = Ui.text(this, "检查 WiFi、校园网、时间、回执与蓝牙", 11, Ui.TERTIARY, false);
        tvSelfTest.setPadding(0, dp(4), 0, dp(4));
        dev.addView(tvSelfTest);
        col.addView(dev);

        GlassCard maint = card();
        maint.addView(section(R.drawable.ic_clock, "定时"));
        final Switch[] schedSw = new Switch[1];
        schedSw[0] = addSwitchRow(maint, "清除所有定时", false,
                new Checked() {
                    @Override public void onChecked(boolean v) {
                        if (!v) return;
                        final java.util.List<Schedule> backup = copySlots();
                        slots.clear();
                        renderSchedules();
                        final Switch sw = schedSw[0];
                        sw.post(new Runnable() { @Override public void run() { sw.setChecked(false); } });
                        send("SCH|CLR", null, "", new Runnable() {
                            @Override public void run() {
                                restoreSlots(backup);
                                renderSchedules();
                            }
                        });
                    }
                });
        maint.addView(Ui.divider(this));
        final Switch[] timerSw = new Switch[1];
        timerSw[0] = addSwitchRow(maint, "清除所有倒计时", false,
                new Checked() {
                    @Override public void onChecked(boolean v) {
                        if (!v) return;
                        final long prevTarget = timerTarget;
                        final boolean prevOn = timerOn;
                        timerTarget = 0;
                        updateTimerText();
                        final Switch sw = timerSw[0];
                        sw.post(new Runnable() { @Override public void run() { sw.setChecked(false); } });
                        send("TMR|DEL", null, "", new Runnable() {
                            @Override public void run() {
                                timerTarget = prevTarget;
                                timerOn = prevOn;
                                updateTimerText();
                            }
                        });
                    }
                });
        GlassCard look = card();
        look.addView(section(R.drawable.ic_image, "外观"));
        LinearLayout wallRow = row();
        wallRow.setPadding(0, dp(12), 0, dp(12));
        wallRow.addView(Ui.text(this, "壁纸", 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        tvWallName = Ui.text(this, wallLabel(), 14, Ui.SUB, false);
        wallRow.addView(tvWallName);
        wallRow.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        wallRow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                prefs.setPage(page);
                showWallpaperSheet(v);
            }
        });
        look.addView(wallRow);
        look.addView(Ui.divider(this));
        swGlass = addSwitchRow(look, "液态玻璃", glassOn, new Checked() {
            @Override public void onChecked(boolean v) {
                glassOn = v;
                prefs.setGlass(v);
                recreateKeepPage();
            }
        });
        look.addView(Ui.divider(this));
        // 玻璃雾度：三档即时生效（GlassKit 统一改所有玻璃的采样模糊量）
        addSegRow(look, "玻璃雾度", new String[]{"清透", "标准", "磨砂"}, prefs.frost(),
                new Selector() {
                    @Override public void onSelect(int idx) {
                        prefs.setFrost(idx);
                        GlassKit.setFrostDensity(idx);
                    }
                });
        look.addView(Ui.divider(this));
        addSwitchRow(look, "翻页动态模糊", blurOn, new Checked() {
            @Override public void onChecked(boolean v) {
                blurOn = v;
                prefs.setBlurOn(v);
                if (!v) clearWallMotionBlur((int) pageOffset);
            }
        });
        look.addView(Ui.divider(this));
        addSegRow(look, "模糊强度", new String[]{"微弱", "适中", "明显"}, blurLevel,
                new Selector() {
                    @Override public void onSelect(int idx) {
                        blurLevel = idx;
                        prefs.setBlurLevel(idx);
                        resetBlurSteps();
                    }
                });
        col.addView(look);

        GlassCard note = card();
        note.addView(section(R.drawable.ic_tab_bell, "通知"));
        swNotify = addSwitchRow(note, "系统通知", notifyOn, new Checked() {
            @Override public void onChecked(boolean v) {
                notifyOn = v;
                prefs.setNotifyOn(v);
            }
        });
        col.addView(note);

        // 每个按钮独立控制 QQ 回执（关掉的按钮，指令会带 |Q0，设备就不推 QQ）
        GlassCard qqCard = card();
        qqCard.addView(section(R.drawable.ic_tab_bell, "QQ 回执"));
        addSwitchRow(qqCard, "开启时通知", qqEnabled("EOPEN"), new Checked() {
            @Override public void onChecked(boolean v) { setQqEnabled("EOPEN", v); }
        });
        qqCard.addView(Ui.divider(this));
        addSwitchRow(qqCard, "关闭时通知", qqEnabled("EOFF"), new Checked() {
            @Override public void onChecked(boolean v) { setQqEnabled("EOFF", v); }
        });
        qqCard.addView(Ui.divider(this));
        addSwitchRow(qqCard, "翻转时通知", qqEnabled("ETOG"), new Checked() {
            @Override public void onChecked(boolean v) { setQqEnabled("ETOG", v); }
        });
        qqCard.addView(Ui.divider(this));
        addSwitchRow(qqCard, "切常驻时通知", qqEnabled("WAKE"), new Checked() {
            @Override public void onChecked(boolean v) { setQqEnabled("WAKE", v); }
        });
        qqCard.addView(Ui.divider(this));
        addSwitchRow(qqCard, "切休眠时通知", qqEnabled("SLEEP"), new Checked() {
            @Override public void onChecked(boolean v) { setQqEnabled("SLEEP", v); }
        });
        TextView qqHint = Ui.text(this, "插座指令会先挂 1 秒，1 秒内按别的键可改", 11, Ui.TERTIARY, false);
        qqHint.setPadding(0, dp(10), 0, 0);
        qqCard.addView(qqHint);
        col.addView(qqCard);

        GlassCard ntfyCard = card();
        ntfyCard.addView(section(R.drawable.ic_wifi, "传输通道"));
        LinearLayout usageRow = row();
        usageRow.setPadding(0, dp(10), 0, dp(10));
        usageRow.addView(Ui.text(this, "今日消息", 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        tvUsage = Ui.text(this, usageText(), 14, Ui.SUB, false);
        usageRow.addView(tvUsage);
        ntfyCard.addView(usageRow);
        ntfyCard.addView(Ui.divider(this));
        // 频道细节（指令/状态/MQTT/回落）收进二级菜单，避免一打开设置就被围观
        LinearLayout chRow = row();
        chRow.setPadding(0, dp(10), 0, dp(10));
        chRow.addView(Ui.text(this, "指令 / 状态频道", 14, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        chRow.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        chRow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { showChannelsSheet(v); }
        });
        ntfyCard.addView(chRow);
        TextView quota = Ui.text(this, "MQTT 优先；校园网封端口时自动回落 ntfy", 11, Ui.TERTIARY, false);
        quota.setPadding(0, dp(6), 0, 0);
        ntfyCard.addView(quota);
        col.addView(ntfyCard);

        GlassCard about = card();
        about.addView(section(R.drawable.ic_tab_gear, "关于"));
        LinearLayout ver = row();
        ver.setPadding(0, dp(10), 0, dp(10));
        ver.addView(Ui.text(this, "版本", 14, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        ver.addView(Ui.text(this, "1.8 · Android 原生", 14, Ui.SUB, false));
        about.addView(ver);
        col.addView(about);

        GlassCard diag = card();
        diag.addView(section(R.drawable.ic_tab_gear, "诊断"));
        LinearLayout crashRow = row();
        crashRow.setPadding(0, dp(12), 0, dp(12));
        crashRow.addView(Ui.text(this, "上次崩溃", 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        tvCrash = Ui.text(this, CrashLog.read(this).isEmpty() ? "无" : "查看", 14,
                CrashLog.read(this).isEmpty() ? Ui.SUB : Ui.AMBER, false);
        crashRow.addView(tvCrash);
        crashRow.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        crashRow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { showCrashSheet(v); }
        });
        diag.addView(crashRow);
        col.addView(diag);
    }

    private void showCrashSheet(View origin) {
        String s = CrashLog.read(this);
        if (s.isEmpty()) { toast("没有崩溃记录"); return; }
        final Sheet sheet = Sheet.create(this).title("上次崩溃").origin(origin);
        ScrollView sv = new ScrollView(this);
        TextView tv = Ui.text(this, s, 10, Ui.SUB, false);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextIsSelectable(true);
        sv.addView(tv);
        sv.setLayoutParams(new LinearLayout.LayoutParams(MATCH, dp(320)));
        sheet.content(sv);
        sheet.secondary("清除记录", new Runnable() {
            @Override public void run() {
                CrashLog.clear(MainActivity.this);
                if (tvCrash != null) { tvCrash.setText("无"); tvCrash.setTextColor(Ui.SUB); }
                sheet.dismiss();
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    /** 传输通道二级菜单：指令/状态/MQTT/回落 四条详情，平时不外露 */
    private void showChannelsSheet(View origin) {
        LinearLayout box = column();
        box.addView(channelLine("指令频道", NtfyClient.CMD_TOPIC));
        box.addView(Ui.divider(this));
        box.addView(channelLine("状态频道", NtfyClient.STATUS_TOPIC));
        box.addView(Ui.divider(this));
        box.addView(channelLine("MQTT", "broker.emqx.io:8883"));
        box.addView(Ui.divider(this));
        box.addView(channelLine("回落通道", "ntfy.sh · 443"));
        Sheet sheet = Sheet.create(this).origin(origin).title("传输通道详情").content(box);
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private LinearLayout channelLine(String label, String value) {
        LinearLayout r = row();
        r.setPadding(0, dp(10), 0, dp(10));
        r.addView(Ui.text(this, label, 14, Look.text(), false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        TextView v = Ui.text(this, value, 11, Look.sub(), false);
        v.setTextIsSelectable(true);   // 需要时可以长按复制
        r.addView(v);
        return r;
    }

    private interface Selector { void onSelect(int index); }

    /** 三档分段选择：左侧标题 + 右侧三个小玻璃胶囊，选中档用强调色底 */
    private void addSegRow(ViewGroup card, String label, String[] options, int selected,
                           final Selector l) {
        LinearLayout r = row();
        r.setPadding(0, dp(12), 0, dp(12));
        r.addView(Ui.text(this, label, 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));

        final TextView[] pills = new TextView[options.length];
        for (int i = 0; i < options.length; i++) {
            final int idx = i;
            final TextView p = new TextView(this);
            p.setText(options[i]);
            p.setTextSize(12);
            p.setGravity(Gravity.CENTER);
            p.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
            p.setPadding(dp(11), dp(6), dp(11), dp(6));
            applySegStyle(p, i == selected);
            p.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                    for (int k = 0; k < pills.length; k++) applySegStyle(pills[k], k == idx);
                    l.onSelect(idx);
                }
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(WRAP, WRAP);
            if (i > 0) lp.leftMargin = dp(6);
            pills[i] = p;
            r.addView(p, lp);
        }
        card.addView(r);
    }

    private void applySegStyle(TextView p, boolean on) {
        if (on) {
            p.setTextColor(Look.isLight() ? 0xFF0B7A3B : 0xFF30D158);
            p.setBackground(Ui.pill(this, Look.accentOverlay(), Look.accent(), 14f));
        } else {
            p.setTextColor(Look.sub());
            p.setBackground(Ui.pill(this, Look.chipFill(), Look.chipLine(), 14f));
        }
    }

    private interface Checked { void onChecked(boolean v); }

    private Switch addSwitchRow(ViewGroup card, String label, boolean checked2,
                                final Checked l) {
        LinearLayout r = row();
        r.setPadding(0, dp(12), 0, dp(12));
        r.addView(Ui.text(this, label, 15, Ui.TEXT, false),
                new LinearLayout.LayoutParams(0, WRAP, 1f));
        final Switch sw = new Switch(this);
        sw.setChecked(checked2);
        int[][] states = {{android.R.attr.state_checked}, {}};
        sw.setTrackTintList(new ColorStateList(states, new int[]{Ui.GREEN, Look.chipFill()}));
        // 圆圈做成一颗玻璃珠：径向渐变高光偏左上 + 半透玻璃体 + 灰蓝描边。
        // 注意 GradientDrawable 没有固有尺寸，必须 setSize，否则 Switch 把 thumb 缩成 0（看不见）
        android.graphics.drawable.GradientDrawable bead =
                new android.graphics.drawable.GradientDrawable();
        bead.setShape(android.graphics.drawable.GradientDrawable.OVAL);
        bead.setGradientType(android.graphics.drawable.GradientDrawable.RADIAL_GRADIENT);
        bead.setGradientCenter(0.35f, 0.3f);
        bead.setColors(new int[]{0xF2FFFFFF, 0xD8F2F6FA, 0xAAC9D4DE});
        bead.setGradientRadius(dp(13));
        bead.setSize(dp(26), dp(26));
        bead.setStroke(dp(1), 0x596B7280);
        sw.setThumbDrawable(bead);
        sw.setOnCheckedChangeListener(new android.widget.CompoundButton.OnCheckedChangeListener() {
            @Override public void onCheckedChanged(android.widget.CompoundButton b, boolean v) {
                b.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                l.onChecked(v);
            }
        });
        r.addView(sw);
        card.addView(r);
        return sw;
    }

    private void recreateKeepPage() {
        prefs.setPage(page);
        recreate();
    }

    // ------------------------------------------------------------------ 底部导航（TabBarView 自绘，见 buildRoot）

    /** 当前页面位置：0..2，拖动时是小数（三页横排的连续位置） */
    private float pageOffset = 0f;
    private boolean pageSettling = false;
    private boolean draggingPage = false;
    private android.animation.ValueAnimator pageAnim;

    private void showPage(int idx, boolean animate) {
        if (idx < 0 || idx > 2) return;
        boolean fromSwipe = Math.abs(pageOffset - idx) > 0.02f;
        if (idx == page && !fromSwipe && pages[idx].getVisibility() == View.VISIBLE) return;
        int old = page;
        page = idx;
        prefs.setPage(idx);
        tabBar.setSelected(idx, animate);

        if (animate && Ui.animationsOn(this)) {
            tvTitle.animate().alpha(0f).setDuration(90).setInterpolator(Ui.EASE_OUT)
                    .withEndAction(new Runnable() {
                        @Override public void run() {
                            tvTitle.setText(PAGE_TITLES[idx]);
                            tvTitle.animate().alpha(1f).setDuration(160).start();
                        }
                    }).start();
        } else {
            tvTitle.setText(PAGE_TITLES[idx]);
        }

        if (!animate || !Ui.animationsOn(this)) {
            pageOffset = idx;
            for (int i = 0; i < 3; i++) {
                ScrollView p = pages[i];
                p.animate().cancel();
                p.setTranslationX(0f);
                p.setAlpha(1f);
                p.setVisibility(i == idx ? View.VISIBLE : View.GONE);
                resetCards(i);
            }
            pageShown[idx] = true;
            bindFrost();
            GlassKit.invalidateGroup(pageCols[idx]);
            clearWallMotionBlur(idx);   // 非动画落位：确保不残留动态模糊
            lastFrostAt = 0;
            scheduleFrost();
            applyLocalTone();
            if (idx == 1) querySchedIfNeeded();
            return;
        }

        if (fromSwipe) {
            animateOffsetTo(idx, old);
            return;
        }

        // 点击 tab 也走同一套连续位移模型：三个页面一起平移，
        // 不再用「离场页退 30% + 入场页回弹」两段动画（那两段最容易抽搐）
        animateOffsetTo(idx, old);
    }

    private void resetCards(int idx) {
        LinearLayout col = pageCols[idx];
        if (col == null) return;
        for (int i = 0; i < col.getChildCount(); i++) {
            View c = col.getChildAt(i);
            c.animate().cancel();
            c.setTranslationX(0f);
            c.setAlpha(1f);
        }
    }

    // ------------------------------------------------------------------ 跟手翻页

    /** 渐进模糊条跟随当前页滚动 */
    private void bindFrost() {
        ScrollView p = pages[page];
        if (p == null) return;
        if (frostTop != null) frostTop.bindScrollView(p);
        if (frostBottom != null) frostBottom.bindScrollView(p);
    }

    /** 栏背后的磨砂条：直接采样「模糊后的壁纸」，零开销。
     *  之前是每 700ms 把整页 draw() 成快照 —— 整页重绘一次就是一次掉帧，是抽搐的最后一环。 */
    private void scheduleFrost() {
        if (frostJob != null) ui.removeCallbacks(frostJob);
        if (draggingPage || pageSettling) return;
        frostJob = new Runnable() {
            @Override public void run() {
                frostJob = null;
                applyLocalTone();     // 只刷新文字明暗（有模式守卫，通常直接返回）
            }
        };
        ui.postDelayed(frostJob, 700);
    }

    /** 每个卡片按自己身后那块壁纸的明暗，单独选黑字还是白字 */
    private void applyLocalTone() {
        ScrollView p = pages[page];
        if (p != null && p.getVisibility() == View.VISIBLE) {
            View col = p.getChildAt(0);
            if (col instanceof ViewGroup) {
                ViewGroup g = (ViewGroup) col;
                for (int i = 0; i < g.getChildCount(); i++) {
                    View c = g.getChildAt(i);
                    if (c.getWidth() <= 0 || c.getVisibility() != View.VISIBLE) continue;
                    int[] loc = new int[2];
                    c.getLocationOnScreen(loc);
                    float lum = Adaptive.regionLuminance(loc[0], loc[1], c.getWidth(), c.getHeight());
                    Ui.tone(c, lum > 0.58f);
                }
            }
        }
        if (topBar != null && topBar.getWidth() > 0) {
            int[] loc = new int[2];
            topBar.getLocationOnScreen(loc);
            float lum = Adaptive.regionLuminance(loc[0], loc[1],
                    topBar.getWidth(), topBar.getHeight());
            Ui.tone(topBar, lum > 0.58f);
        }
    }

    /** 按连续位置摆放三页。
     *  华丽感来自「视差错峰」：每张卡片带略不同的跟随系数，一次滑动里就有层次，
     *  不需要落位后的二次飞入（那才是视觉抽搐）。 */
    private void applyOffset(float off) {
        applyWallMotionBlur(off);
        int w = pageHost.getWidth();
        if (w <= 0) w = getResources().getDisplayMetrics().widthPixels;
        for (int i = 0; i < 3; i++) {
            ScrollView p = pages[i];
            if (p == null) continue;
            float dx = (i - off) * w;
            if (Math.abs(dx) >= w * 1.5f) {
                p.setVisibility(View.GONE);
                p.setTranslationX(0f);
                p.setAlpha(1f);
                continue;
            }
            p.setVisibility(View.VISIBLE);
            p.setTranslationX(dx);
            float t = Math.min(1f, Math.abs(dx) / w);
            p.setAlpha(1f - t * 0.25f);

            // 视差错峰：卡片按序号取 0.92~1.06 的跟随系数，
            // 页面滑动时卡片彼此错开一点点，产生立体层次（归位时自然对齐，无二次动画）。
            // 同时逐帧 invalidate 玻璃：容器平移不会重录子视图显示列表，
            // 不踢这一下，玻璃就冻结在旧位置的采样上 —— 那就是之前"图片糊在组件上"的来源。
            LinearLayout col = pageCols[i];
            if (col != null && Math.abs(dx) > 0.5f) {
                int n = col.getChildCount();
                for (int k = 0; k < n; k++) {
                    View c = col.getChildAt(k);
                    if (c == null) continue;
                    float factor = 0.92f + 0.04f * (k % 4);
                    c.setTranslationX(-dx * (factor - 1f));
                }
                // 逐帧重绘该页所有玻璃（含卡片里叠的按钮玻璃）
                GlassKit.invalidateGroup(col);
            }
        }
    }

    // ------------------------------------------------------------------ 动态模糊

    private android.graphics.RenderEffect[] wallBlur;
    private float lastAppliedOffset = 0f;
    private int lastWallBlurStep = -1;
    private boolean blurOn = true;
    private int blurLevel = 0;   // 0 微弱 / 1 适中 / 2 明显

    /** 每档强度对应的最大模糊半径（dp）：微弱 2.5dp，适中 5dp，明显 9dp */
    private float blurMaxDp() {
        if (blurLevel <= 0) return 2.5f;
        if (blurLevel == 1) return 5.0f;
        return 9.0f;
    }

    /** 翻页动态模糊：位移越快档位越高。壁纸与可见页面一起进模糊 —— 整屏的运动感，
     *  预建 4 档只在跨档时切换；落位（v=0）立即全部清掉恢复锐利 */
    private void applyWallMotionBlur(float off) {
        if (bg == null) return;
        float v = Math.abs(off - lastAppliedOffset);
        lastAppliedOffset = off;
        int step = (blurOn && v > 0.002f) ? Math.min(4, (int) (v * 60f) + 1) : 0;
        if (step == lastWallBlurStep) return;
        lastWallBlurStep = step;
        try {
            android.graphics.RenderEffect e = step == 0 ? null : wallStep(step);
            bg.setRenderEffect(e);
            for (int i = 0; i < 3; i++) {
                ScrollView p = pages[i];
                if (p != null && p.getVisibility() == View.VISIBLE) p.setRenderEffect(e);
            }
        } catch (Throwable ignored) { }
    }

    /** 强制清掉动态模糊（非动画落位 / 落位兜底 / 关闭开关时用） */
    private void clearWallMotionBlur(int at) {
        lastAppliedOffset = at;
        lastWallBlurStep = -1;
        applyWallMotionBlur(at);
    }

    /** 设置页改强度时：丢弃旧档位重建成新半径 */
    private void resetBlurSteps() {
        wallBlur = null;
        lastWallBlurStep = -1;
    }

    private android.graphics.RenderEffect wallStep(int step) {
        if (wallBlur == null) {
            wallBlur = new android.graphics.RenderEffect[5];
            float den = getResources().getDisplayMetrics().density;
            float maxDp = blurMaxDp();
            for (int i = 1; i < 5; i++) {
                float r = maxDp * i / 4f * den;
                wallBlur[i] = android.graphics.RenderEffect.createBlurEffect(
                        r, r, android.graphics.Shader.TileMode.CLAMP);
            }
        }
        return wallBlur[step];
    }

    private void stopPageAnim() {
        if (pageAnim != null) {
            pageAnim.removeAllListeners();   // 关键：cancel 不再触发"假落位"
            pageAnim.cancel();
            pageAnim = null;
        }
        pageSettling = false;
        draggingPage = true;
    }

    private void animateOffsetTo(final int target, final int old) {
        if (pages[target] != null) pages[target].setVisibility(View.VISIBLE);
        stopPageAnim();
        draggingPage = false;
        pageSettling = true;
        pageAnim = android.animation.ValueAnimator.ofFloat(pageOffset, (float) target);
        pageAnim.setDuration(380);
        pageAnim.setInterpolator(Ui.EASE_OUT);
        pageAnim.addUpdateListener(new android.animation.ValueAnimator.AnimatorUpdateListener() {
            @Override public void onAnimationUpdate(android.animation.ValueAnimator a) {
                pageOffset = (Float) a.getAnimatedValue();
                applyOffset(pageOffset);
                if (tabBar != null) tabBar.followProgress(pageOffset);
            }
        });
        pageAnim.addListener(new android.animation.AnimatorListenerAdapter() {
            @Override public void onAnimationEnd(android.animation.Animator a) {
                if (a != pageAnim) return;   // 已被新动画/手势接管，不要"假落位"
                pageAnim = null;
                pageSettling = false;
                pageOffset = target;
                for (int i = 0; i < 3; i++) {
                    ScrollView p = pages[i];
                    if (p == null) continue;
                    p.setTranslationX(0f);
                    p.setAlpha(1f);
                    p.setVisibility(i == target ? View.VISIBLE : View.GONE);
                }
                LinearLayout col = pageCols[target];
                if (col != null) {
                    for (int k = 0; k < col.getChildCount(); k++) {
                        View c = col.getChildAt(k);
                        if (c != null) c.setTranslationX(0f);
                    }
                    // 落位后玻璃再采样一次（此时页面 translationX 已归零）
                    GlassKit.invalidateGroup(col);
                }
                pageShown[target] = true;
                bindFrost();
                clearWallMotionBlur(target);   // 落位兜底：动态模糊全部撤掉
                applyLocalTone();
                if (target == 1) querySchedIfNeeded();
            }
        });
        pageAnim.start();
    }

    private void querySchedIfNeeded() {
        long now = System.currentTimeMillis();
        if (now - lastSchedQuery < 15000) return;
        lastSchedQuery = now;
        publishBackground("SCH|LIST");
    }

    // ------------------------------------------------------------------ 指令与乐观更新

    private void send(final String cmd, final TextView statusView,
                      final String waiting, final Runnable rollback) {
        send(cmd, statusView, waiting, rollback, 45000);
    }

    private void send(final String cmd, final TextView statusView,
                      final String waiting, final Runnable rollback, final long timeoutMs) {
        // 插座/模式指令先挂 1 秒再发：按错了立刻按别的键，前一条就作废，
        // 不会白耗一次通道额度、也不会真把插座切来切去
        if (needsHold(cmd)) {
            if (queuedSend != null) { ui.removeCallbacks(queuedSend); queuedSend = null; }
            if (statusView != null) {
                statusView.setText("1 秒后执行，按别的键可改");
                statusView.setTextColor(Ui.AMBER);
            }
            queuedSend = new Runnable() {
                @Override public void run() {
                    queuedSend = null;
                    doSend(cmd, statusView, waiting, rollback, timeoutMs);
                }
            };
            ui.postDelayed(queuedSend, 1000);
            return;
        }
        doSend(cmd, statusView, waiting, rollback, timeoutMs);
    }

    /** 需要"1 秒后悔期"的指令：插座动作与模式切换 */
    private static boolean needsHold(String cmd) {
        return "EOPEN".equals(cmd) || "EOFF".equals(cmd) || "ETOG".equals(cmd)
                || "WAKE".equals(cmd) || "SLEEP".equals(cmd);
    }

    // ---- 每个按钮独立的 QQ 回执开关（存本地，随指令带 |Q0 告诉设备） ----

    private boolean qqEnabled(String cmd) {
        return getSharedPreferences("plug", MODE_PRIVATE)
                .getBoolean("qq_" + cmd, true);
    }

    private void setQqEnabled(String cmd, boolean on) {
        getSharedPreferences("plug", MODE_PRIVATE)
                .edit().putBoolean("qq_" + cmd, on).apply();
    }

    private void doSend(final String cmd, final TextView statusView,
                        final String waiting, final Runnable rollback, final long timeoutMs) {
        String out = cmd;
        // QQ 回执按按钮单独开关：关掉的就在指令后面带 |Q0
        if (needsHold(cmd) && !qqEnabled(cmd)) out = cmd + "|Q0";
        final String sendCmd = out;
        pendingCmd = cmd;          // 回执里的 cmd 是去掉 |Q0 的原始名，匹配用它
        pendingSince = System.currentTimeMillis();
        pendingRollback = rollback;
        if (statusView != null) {
            statusView.setText(waiting);
            statusView.setTextColor(Ui.AMBER);
        }
        prefs.addUsage(1);
        updateUsageText();

        ntfy.publish(sendCmd, new NtfyClient.PublishListener() {
            @Override public void onResult(boolean ok, String detail) {
                if (!ok) {
                    pendingCmd = null;
                    pendingRollback = null;
                    boolean limited = detail != null && detail.contains("429");
                    if (statusView != null) {
                        statusView.setText(limited
                                ? "通道限流，状态已按本地更新" : "发送失败：" + detail);
                        statusView.setTextColor(limited ? Ui.AMBER : Ui.RED);
                    }
                    if (!limited) runRollback();
                    toast(limited ? "消息通道限流，本地状态已更新" : "发送失败，已恢复");
                } else {
                    ui.postDelayed(new Runnable() {
                        @Override public void run() { pollOnce(); }
                    }, 900);
                }
            }
        });
        ui.postDelayed(new Runnable() {
            @Override public void run() {
                if (pendingCmd != null && pendingCmd.equals(cmd)
                        && System.currentTimeMillis() - pendingSince >= timeoutMs) {
                    // 指令很可能已经送达，只是回执被限流。不要回滚，避免“关掉了又显示开着”。
                    pendingCmd = null;
                    pendingRollback = null;
                    if (statusView != null) {
                        statusView.setText("设备未回复（可能被限流）");
                        statusView.setTextColor(Ui.AMBER);
                    }
                }
            }
        }, timeoutMs);
    }

    private void runRollback() {
        if (pendingRollback != null) {
            try { pendingRollback.run(); } catch (Exception ignored) { }
            pendingRollback = null;
        }
    }

    private void publishBackground(String cmd) {
        prefs.addUsage(1);
        updateUsageText();
        ntfy.publish(cmd, null);
    }

    private void confirmCommand(final CommandConfig.Cmd c, View origin) {
        String msg = c.tip == null || c.tip.isEmpty() ? "确定执行 " + c.label + "？" : c.tip;
        final Sheet sheet = Sheet.create(this).title(c.label).origin(origin);
        TextView text = Ui.text(this, msg, 14, Ui.SUB, false);
        text.setLineSpacing(dp(4), 1f);
        sheet.content(text);
        sheet.primary("确定", new Runnable() {
            @Override public void run() {
                sheet.dismiss();
                if ("SLEEP".equals(c.cmd)) {
                    final String prev = modeValue;
                    setMode("SLEEP");
                    send(c.cmd, tvPending, "正在切换…", new Runnable() {
                        @Override public void run() { setMode(prev); }
                    });
                } else if ("WAKE".equals(c.cmd)) {
                    final String prev = modeValue;
                    setMode("WAKE");
                    send(c.cmd, tvPending, "正在切换…", new Runnable() {
                        @Override public void run() { setMode(prev); }
                    });
                } else {
                    send(c.cmd, tvPending, "正在发送…", null);
                }
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    // ------------------------------------------------------------------ 状态与轮询

    private final Runnable poller = new Runnable() {
        @Override public void run() {
            pollOnce();
            ui.postDelayed(this, pendingCmd != null ? 3000 : 8000);
        }
    };

    private void pollOnce() {
        if (polling) return;
        polling = true;
        String since = prefs.lastId();
        if (since == null || since.isEmpty()) since = "2h";
        ntfy.pollStatus(since, new NtfyClient.StatusListener() {
            @Override public void onStatus(JSONObject o, String id, long timeSec) {
                handleStatus(o, id, timeSec);
            }
        }, new NtfyClient.DoneListener() {
            @Override public void onDone(boolean ok) {
                polling = false;
                updateLink();
            }
        });
    }

    private void updateLink() {
        // 两件事分开看：云端（MQTT 长连接）通不通，设备（最近一次回执）活不活
        boolean cloud = ntfy.isConnected();
        boolean dev = lastDeviceAt > 0
                && (System.currentTimeMillis() - lastDeviceAt) < 180000;
        if (cloud && dev) {
            tvLink.setText("设备在线");
            tvLink.setTextColor(Ui.GREEN);
        } else if (cloud) {
            tvLink.setText("设备离线");
            tvLink.setTextColor(Ui.AMBER);
        } else {
            tvLink.setText("云端断开");
            tvLink.setTextColor(Ui.RED);
        }
    }

    private void handleStatus(JSONObject o, String id, long timeSec) {
        prefs.setLastId(id);
        prefs.addUsage(1);
        lastDeviceAt = System.currentTimeMillis();
        updateLink();

        String type = o.optString("type", "");
        String cmd = o.optString("cmd", "");
        String msg = o.optString("msg", "");
        String mode = o.optString("mode", "");
        String plug = o.optString("plug", "");
        String ip = o.optString("ip", "");
        boolean ok = o.optBoolean("ok", false);
        long ts = o.optLong("ts", 0);

        if (!mode.isEmpty()) setMode(mode);
        if (!plug.isEmpty()) setPlug(plug);
        if (!ip.isEmpty() && !"0.0.0.0".equals(ip) && !"-".equals(ip)) {
            tvUpdated.setText("设备 " + ip + (ts > 0 ? " · " + hhmm.format(new Date(ts * 1000)) : ""));
        } else if (ts > 0) {
            tvUpdated.setText("上次同步 " + hhmm.format(new Date(ts * 1000)));
        }
        prefs.setLastState(mode, plug, ip, ts);
        updateUsageText();

        if (pendingCmd != null && cmdMatches(pendingCmd, cmd)) {
            if (!ok && pendingRollback != null) runRollback();
            pendingRollback = null;
            pendingCmd = null;
            if (tvPending != null) {
                tvPending.setText(ok ? "" : msg);
                tvPending.setTextColor(ok ? Ui.SUB : Ui.RED);
            }
            if (!ok) toast(msg);
        }

        if (type.equals("reply")) {
            if ("SELFTEST".equals(cmd) && tvSelfTest != null) {
                tvSelfTest.setText(msg);
                tvSelfTest.setTextColor(ok ? Ui.GREEN : Ui.RED);
            }
            if ("CHECK".equals(cmd) && tvAnnStatus != null) {
                tvAnnStatus.setText(msg);
                tvAnnStatus.setTextColor(ok ? Ui.SUB : Ui.RED);
            }
            if ("INTERVAL".equals(cmd) && ok) {
                intervalMin = prefs.intervalMin();
                tvIntervalVal.setText(intervalMin + " 分钟");
            }
            if (timeSec * 1000L > appStartMs - 120000L) {
                notifyNow(ok ? "指令完成" : "指令未完成", msg);
            }
        } else if (type.equals("state")) {
            if ("BOOT".equals(cmd) && timeSec * 1000L > appStartMs - 120000L) {
                notifyNow("设备已上线", msg);
            }
        } else if (type.equals("sched")) {
            applySched(o);
            if (pendingCmd != null && (pendingCmd.startsWith("SCH|") || pendingCmd.startsWith("TMR|"))) {
                pendingRollback = null;
                pendingCmd = null;
            }
        } else if (type.equals("check")) {
            long cts = ts > 0 ? ts : (long) (System.currentTimeMillis() / 1000);
            int n = o.optInt("new", 0);
            int total = o.optInt("total", 0);
            prefs.setCheck(cts, n, total);
            updateLastCheck();
            if (tvAnnStatus != null) {
                tvAnnStatus.setText(msg);
                tvAnnStatus.setTextColor(Ui.SUB);
            }
        } else if (type.equals("timer")) {
            timerTarget = 0;
            updateTimerText();
            toast(msg);
        }
    }

    private boolean cmdMatches(String pending, String reply) {
        if (pending == null || reply == null || reply.isEmpty()) return false;
        int bar = pending.indexOf('|');
        String base = bar > 0 ? pending.substring(0, bar) : pending;
        if (base.equals(reply) || pending.equals(reply)) return true;
        return reply.equals("PLUG") || reply.equals("-");
    }

    private void setMode(String mode) {
        modeValue = mode;
        String v = "WAKE".equals(mode) ? "常驻" : "SLEEP".equals(mode) ? "休眠" : "未知";
        if (!TextUtils.equals(tvMode.getText(), v)) Ui.refreshValue(tvMode, this);
        tvMode.setText(v);
        tvMode.setTextColor("WAKE".equals(mode) ? Ui.GREEN
                : "SLEEP".equals(mode) ? Ui.BLUE : Ui.GRAY);
    }

    private void setPlug(String plug) {
        plugValue = plug;
        String v = "ON".equals(plug) ? "开着" : "OFF".equals(plug) ? "关着" : "未知";
        if (!TextUtils.equals(tvPlug.getText(), v)) Ui.refreshValue(tvPlug, this);
        tvPlug.setText(v);
        tvPlug.setTextColor("ON".equals(plug) ? Ui.GREEN
                : "OFF".equals(plug) ? Ui.RED : Ui.GRAY);
    }

    private void restoreCachedState() {
        if (!prefs.lastMode().isEmpty()) setMode(prefs.lastMode());
        if (!prefs.lastPlug().isEmpty()) setPlug(prefs.lastPlug());
        long ts = prefs.lastTs();
        if (!prefs.lastIp().isEmpty()) {
            tvUpdated.setText("设备 " + prefs.lastIp()
                    + (ts > 0 ? " · " + hhmm.format(new Date(ts * 1000)) : ""));
        } else if (ts > 0) {
            tvUpdated.setText("上次同步 " + hhmm.format(new Date(ts * 1000)));
        }
        updateLastCheck();
        tvIntervalVal.setText(intervalMin + " 分钟");
        updateUsageText();
        if (!prefs.schedJson().isEmpty()) {
            try { applySched(new JSONObject(prefs.schedJson())); } catch (Exception ignored) { }
        }
    }

    // ------------------------------------------------------------------ 定时

    private void applySched(JSONObject o) {
        intervalMin = o.optInt("interval", intervalMin);
        prefs.setIntervalMin(intervalMin);
        tvIntervalVal.setText(intervalMin + " 分钟");

        slots.clear();
        JSONArray arr = o.optJSONArray("slots");
        if (arr != null) {
            for (int i = 0; i < arr.length(); i++) {
                JSONObject s = arr.optJSONObject(i);
                if (s == null) continue;
                Schedule sc = new Schedule();
                sc.slot = s.optInt("i");
                sc.h = s.optInt("h");
                sc.m = s.optInt("m");
                sc.on = s.optBoolean("on");
                sc.days = s.optInt("days");
                slots.add(sc);
            }
        }
        JSONObject t = o.optJSONObject("timer");
        if (t != null) {
            boolean active = t.optBoolean("active");
            timerOn = t.optBoolean("on");
            int remain = t.optInt("remain", 0);
            timerTarget = active ? System.currentTimeMillis() / 1000 + remain : 0;
        }
        prefs.setSchedJson(o.toString());
        renderSchedules();
        updateTimerText();
    }

    private void renderSchedules() {
        if (schedBox == null) return;
        schedBox.removeAllViews();
        if (slots.isEmpty()) {
            TextView empty = Ui.text(this, "还没有定时", 13, Ui.TERTIARY, false);
            empty.setGravity(Gravity.CENTER);
            empty.setPadding(0, dp(12), 0, dp(6));
            schedBox.addView(empty);
            return;
        }
        sortSlots();
        for (int i = 0; i < slots.size(); i++) {
            final Schedule s = slots.get(i);
            LinearLayout r = row();
            r.setPadding(0, dp(11), 0, dp(11));

            TextView tm = Ui.text(this, String.format(Locale.CHINA, "%02d:%02d", s.h, s.m),
                    20, Ui.TEXT, true);
            r.addView(tm, new LinearLayout.LayoutParams(0, WRAP, 1f));

            TextView detail = Ui.text(this, daysLabel(s.days) + " · " + (s.on ? "开启" : "关闭"),
                    12, Ui.SUB, false);
            detail.setPadding(dp(10), 0, dp(10), 0);
            r.addView(detail);

            ImageView del = Ui.icon(this, R.drawable.ic_trash, 18, Ui.TERTIARY);
            del.setPadding(dp(6), dp(6), dp(6), dp(6));
            del.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) { confirmDelete(s, v); }
            });
            r.addView(del, new LinearLayout.LayoutParams(dp(30), dp(30)));

            r.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) { showScheduleSheet(s, v); }
            });
            schedBox.addView(r);
            if (i + 1 < slots.size()) schedBox.addView(Ui.divider(this));
        }
    }

    private void sortSlots() {
        java.util.Collections.sort(slots, new java.util.Comparator<Schedule>() {
            @Override public int compare(Schedule a, Schedule b) {
                return (a.h * 60 + a.m) - (b.h * 60 + b.m);
            }
        });
    }

    private String daysLabel(int mask) {
        if (mask == 0x7F) return "每天";
        if (mask == 0x1F) return "周一至周五";
        if (mask == 0x60) return "周六、周日";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 7; i++) {
            if ((mask & (1 << i)) != 0) {
                if (sb.length() > 0) sb.append("、");
                sb.append("周").append(WEEK[i]);
            }
        }
        return sb.length() == 0 ? "未选择" : sb.toString();
    }

    private List<Schedule> copySlots() {
        List<Schedule> out = new ArrayList<>();
        for (Schedule s : slots) {
            Schedule n = new Schedule();
            n.slot = s.slot; n.h = s.h; n.m = s.m; n.on = s.on; n.days = s.days;
            out.add(n);
        }
        return out;
    }

    private void restoreSlots(List<Schedule> snapshot) {
        slots.clear();
        slots.addAll(snapshot);
        renderSchedules();
    }

    // ---- 清理：先确认，再下发；失败/未回执时回滚本地视图 ----

    private void confirmClear(String title, String message, View origin, final Runnable action) {
        final Sheet sheet = Sheet.create(this).title(title).origin(origin);
        TextView text = Ui.text(this, message, 14, Ui.SUB, false);
        text.setLineSpacing(dp(4), 1f);
        sheet.content(text);
        sheet.primary("确定清除", new Runnable() {
            @Override public void run() {
                sheet.dismiss();
                action.run();
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void clearAllSchedules() {
        final List<Schedule> backup = copySlots();
        slots.clear();
        renderSchedules();
        send("SCH|CLR", tvPending, "正在清除定时…", new Runnable() {
            @Override public void run() {
                restoreSlots(backup);
                toast("清除失败，已恢复");
            }
        });
    }

    private void clearAllTimer() {
        final long prevTarget = timerTarget;
        final boolean prevOn = timerOn;
        timerTarget = 0;
        updateTimerText();
        send("TMR|DEL", tvPending, "正在取消倒计时…", new Runnable() {
            @Override public void run() {
                timerTarget = prevTarget;
                timerOn = prevOn;
                updateTimerText();
            }
        });
    }

    private int firstFreeSlot() {
        for (int i = 1; i <= 12; i++) {
            boolean used = false;
            for (Schedule s : slots) if (s.slot == i) { used = true; break; }
            if (!used) return i;
        }
        return 0;
    }

    private void confirmDelete(final Schedule s, View origin) {
        final Sheet sheet = Sheet.create(this).title("删除定时？").origin(origin);
        TextView text = Ui.text(this, String.format(Locale.CHINA, "%02d:%02d %s，%s",
                s.h, s.m, s.on ? "开启" : "关闭", daysLabel(s.days)), 14, Ui.SUB, false);
        sheet.content(text);
        sheet.primaryDanger("删除", new Runnable() {
            @Override public void run() {
                sheet.dismiss();
                final List<Schedule> snapshot = copySlots();
                for (int i = 0; i < slots.size(); i++) {
                    if (slots.get(i).slot == s.slot) { slots.remove(i); break; }
                }
                renderSchedules();
                send("SCH|" + s.slot + "|DEL", null, "", new Runnable() {
                    @Override public void run() { restoreSlots(snapshot); }
                });
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void showScheduleSheet(final Schedule edit, View origin) {
        final Sheet sheet = Sheet.create(this)
                .title(edit != null ? "修改定时" : "添加定时")
                .origin(origin);

        LinearLayout box = column();

        LinearLayout wheels = row();
        final WheelView hw = new WheelView(this);
        hw.setRange(0, 23);
        hw.setValue(edit != null ? edit.h : 7);
        final WheelView mw = new WheelView(this);
        mw.setRange(0, 59);
        mw.setValue(edit != null ? edit.m : 0);
        wheels.addView(hw, new LinearLayout.LayoutParams(0, WRAP, 1f));
        wheels.addView(mw, new LinearLayout.LayoutParams(0, WRAP, 1f));
        box.addView(wheels);

        LinearLayout units = row();
        TextView hu = Ui.text(this, "小时", 11, Ui.TERTIARY, false);
        hu.setGravity(Gravity.CENTER);
        TextView mu = Ui.text(this, "分钟", 11, Ui.TERTIARY, false);
        mu.setGravity(Gravity.CENTER);
        units.addView(hu, new LinearLayout.LayoutParams(0, WRAP, 1f));
        units.addView(mu, new LinearLayout.LayoutParams(0, WRAP, 1f));
        box.addView(units);

        TextView dayTitle = Ui.text(this, "重复", 12, Ui.SUB, true);
        dayTitle.setPadding(0, dp(12), 0, dp(4));
        box.addView(dayTitle);

        final boolean[] days = new boolean[7];
        int mask = edit != null ? edit.days : 0x7F;
        for (int i = 0; i < 7; i++) days[i] = (mask & (1 << i)) != 0;

        LinearLayout dayRow = row();
        final TextView[] chips = new TextView[7];
        for (int i = 0; i < 7; i++) {
            final int idx = i;
            final TextView chip = Ui.text(this, WEEK[i], 13, Ui.SUB, true);
            chip.setGravity(Gravity.CENTER);
            chip.setPadding(0, dp(9), 0, dp(9));
            styleChip(chip, days[i]);
            chip.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    days[idx] = !days[idx];
                    styleChip(chip, days[idx]);
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                }
            });
            chips[i] = chip;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, WRAP, 1f);
            if (i > 0) lp.leftMargin = dp(6);
            dayRow.addView(chip, lp);
        }
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(MATCH, WRAP);
        dlp.topMargin = dp(4);
        box.addView(dayRow, dlp);

        TextView actTitle = Ui.text(this, "到点执行", 12, Ui.SUB, true);
        actTitle.setPadding(0, dp(14), 0, dp(4));
        box.addView(actTitle);

        final boolean[] onState = {edit != null ? edit.on : true};
        final TextView[] act = new TextView[2];
        LinearLayout actRow = row();
        String[] labels = {"开启", "关闭"};
        for (int i = 0; i < 2; i++) {
            final int idx = i;
            TextView b = Ui.text(this, labels[i], 14, Ui.TEXT, true);
            b.setGravity(Gravity.CENTER);
            b.setPadding(0, dp(11), 0, dp(11));
            styleChip(b, onState[0] == (i == 0));
            b.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    onState[0] = idx == 0;
                    styleChip(act[0], onState[0]);
                    styleChip(act[1], !onState[0]);
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                }
            });
            act[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, WRAP, 1f);
            if (i > 0) lp.leftMargin = dp(8);
            actRow.addView(b, lp);
        }
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(MATCH, WRAP);
        alp.topMargin = dp(4);
        box.addView(actRow, alp);

        sheet.content(box);
        if (edit != null) {
            sheet.destructive("删除", new Runnable() {
                @Override public void run() {
                    sheet.dismiss();
                    confirmDelete(edit, null);
                }
            });
        }
        sheet.primary("保存", new Runnable() {
            @Override public void run() {
                int mask2 = 0;
                for (int i = 0; i < 7; i++) if (days[i]) mask2 |= (1 << i);
                if (mask2 == 0) { toast("至少选择一天"); return; }
                int slot = edit != null ? edit.slot : firstFreeSlot();
                if (slot == 0) { toast("最多 12 组定时"); return; }

                Schedule s = new Schedule();
                s.slot = slot; s.h = hw.getValue(); s.m = mw.getValue();
                s.on = onState[0]; s.days = mask2;

                final List<Schedule> snapshot = copySlots();
                boolean replaced = false;
                for (int i = 0; i < slots.size(); i++) {
                    if (slots.get(i).slot == slot) { slots.set(i, s); replaced = true; break; }
                }
                if (!replaced) slots.add(s);
                renderSchedules();
                sheet.dismiss();

                String cmd = "SCH|" + slot + "|" + String.format(Locale.CHINA, "%02d:%02d",
                        s.h, s.m) + "|" + (s.on ? "ON" : "OFF") + "|" + mask2;
                send(cmd, null, "", new Runnable() {
                    @Override public void run() { restoreSlots(snapshot); }
                });
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void styleChip(TextView v, boolean selected) {
        if (selected) {
            v.setBackground(Ui.pill(this, Look.accentOverlay(), Ui.GREEN, 18));
            v.setTextColor(Ui.TEXT);
        } else {
            v.setBackground(Ui.pill(this, Look.chipFill(), Look.chipLine(), 18));
            v.setTextColor(Ui.SUB);
        }
    }

    // ------------------------------------------------------------------ 倒计时

    private void showTimerSheet(View origin) {
        final Sheet sheet = Sheet.create(this).title("倒计时").origin(origin);
        LinearLayout box = column();

        LinearLayout wheels = row();
        final WheelView hw = new WheelView(this);
        hw.setRange(0, 24);
        final WheelView mw = new WheelView(this);
        mw.setRange(0, 59);
        mw.setValue(10);
        wheels.addView(hw, new LinearLayout.LayoutParams(0, WRAP, 1f));
        wheels.addView(mw, new LinearLayout.LayoutParams(0, WRAP, 1f));
        box.addView(wheels);

        LinearLayout units = row();
        TextView hu = Ui.text(this, "小时", 11, Ui.TERTIARY, false);
        hu.setGravity(Gravity.CENTER);
        TextView mu = Ui.text(this, "分钟", 11, Ui.TERTIARY, false);
        mu.setGravity(Gravity.CENTER);
        units.addView(hu, new LinearLayout.LayoutParams(0, WRAP, 1f));
        units.addView(mu, new LinearLayout.LayoutParams(0, WRAP, 1f));
        box.addView(units);

        TextView actTitle = Ui.text(this, "到点执行", 12, Ui.SUB, true);
        actTitle.setPadding(0, dp(14), 0, dp(4));
        box.addView(actTitle);

        final boolean[] onState = {true};
        final TextView[] act = new TextView[2];
        LinearLayout actRow = row();
        String[] labels = {"开启", "关闭"};
        for (int i = 0; i < 2; i++) {
            final int idx = i;
            TextView b = Ui.text(this, labels[i], 14, Ui.TEXT, true);
            b.setGravity(Gravity.CENTER);
            b.setPadding(0, dp(11), 0, dp(11));
            styleChip(b, i == 0);
            b.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    onState[0] = idx == 0;
                    styleChip(act[0], onState[0]);
                    styleChip(act[1], !onState[0]);
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                }
            });
            act[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, WRAP, 1f);
            if (i > 0) lp.leftMargin = dp(8);
            actRow.addView(b, lp);
        }
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(MATCH, WRAP);
        alp.topMargin = dp(4);
        box.addView(actRow, alp);

        sheet.content(box);
        if (timerTarget > 0) {
            sheet.secondary("停止倒计时", new Runnable() {
                @Override public void run() {
                    sheet.dismiss();
                    cancelTimerOptimistic();
                }
            });
        }
        sheet.primary("开始", new Runnable() {
            @Override public void run() {
                int total = hw.getValue() * 60 + mw.getValue();
                if (total <= 0) { toast("时间要大于 0"); return; }
                if (total > 1440) { toast("最长 24 小时"); return; }

                final long prevTarget = timerTarget;
                final boolean prevOn = timerOn;
                timerTarget = System.currentTimeMillis() / 1000 + total * 60L;
                timerOn = onState[0];
                updateTimerText();
                sheet.dismiss();

                send("TMR|" + total + "|" + (onState[0] ? "ON" : "OFF"),
                        tvPending, "正在设置倒计时…", new Runnable() {
                            @Override public void run() {
                                timerTarget = prevTarget;
                                timerOn = prevOn;
                                updateTimerText();
                            }
                        });
            }
        });
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void cancelTimerOptimistic() {
        final long prevTarget = timerTarget;
        final boolean prevOn = timerOn;
        timerTarget = 0;
        updateTimerText();
        send("TMR|DEL", tvPending, "正在取消倒计时…", new Runnable() {
            @Override public void run() {
                timerTarget = prevTarget;
                timerOn = prevOn;
                updateTimerText();
            }
        });
    }

    private final Runnable timerTicker = new Runnable() {
        @Override public void run() {
            updateTimerText();
            ui.postDelayed(this, 1000);
        }
    };

    private void updateTimerText() {
        if (tvTimer == null) return;
        if (timerTarget <= 0) {
            tvTimer.setText("未设置");
            tvTimer.setTextColor(Ui.SUB);
            return;
        }
        long left = timerTarget - System.currentTimeMillis() / 1000;
        if (left <= 0) {
            tvTimer.setText("已到点");
            tvTimer.setTextColor(Ui.AMBER);
            return;
        }
        long h = left / 3600, m = (left % 3600) / 60, s = left % 60;
        String t;
        if (h > 0) t = h + " 小时 " + m + " 分后" + (timerOn ? "开启" : "关闭");
        else if (m > 0) t = m + " 分 " + s + " 秒后" + (timerOn ? "开启" : "关闭");
        else t = s + " 秒后" + (timerOn ? "开启" : "关闭");
        tvTimer.setText(t);
        tvTimer.setTextColor(Ui.TEXT);
    }

    // ------------------------------------------------------------------ 公告 / 设置

    private void updateLastCheck() {
        if (tvLastCheck == null) return;
        long ts = prefs.checkTs();
        if (ts <= 0) {
            tvLastCheck.setText("暂无记录");
            return;
        }
        tvLastCheck.setText(hhmm.format(new Date(ts * 1000))
                + " · 新增 " + prefs.checkNew() + " 条");
    }

    private void showIntervalSheet(View origin) {
        final Sheet sheet = Sheet.create(this).title("检测间隔").origin(origin);
        final int[] values = {5, 10, 15, 20, 30, 60, 120};
        LinearLayout box = column();
        for (int i = 0; i < values.length; i++) {
            final int v = values[i];
            LinearLayout r = row();
            r.setPadding(0, dp(13), 0, dp(13));
            r.addView(Ui.text(this, v + " 分钟", 15,
                    v == intervalMin ? Ui.TEXT : Ui.SUB, v == intervalMin),
                    new LinearLayout.LayoutParams(0, WRAP, 1f));
            if (v == intervalMin) {
                r.addView(Ui.icon(this, R.drawable.ic_check, 18, Ui.GREEN),
                        new LinearLayout.LayoutParams(dp(18), dp(18)));
            }
            r.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View view) {
                    view.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                    final int prev = intervalMin;
                    intervalMin = v;
                    prefs.setIntervalMin(v);
                    tvIntervalVal.setText(v + " 分钟");
                    sheet.dismiss();
                    send("INTERVAL|" + v, tvAnnStatus, "正在修改间隔…", new Runnable() {
                        @Override public void run() {
                            intervalMin = prev;
                            prefs.setIntervalMin(prev);
                            tvIntervalVal.setText(prev + " 分钟");
                        }
                    });
                }
            });
            box.addView(r);
            if (i + 1 < values.length) box.addView(Ui.divider(this));
        }
        sheet.content(box);
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void updateUsageText() {
        if (tvUsage == null) return;
        int n = prefs.usageToday();
        tvUsage.setText(n + " / 250");
        tvUsage.setTextColor(n >= 200 ? Ui.AMBER : Ui.SUB);
    }

    private String usageText() { return prefs.usageToday() + " / 250"; }

    private String wallLabel() {
        if (!prefs.wallUri().isEmpty()) return "自定义图片";
        int i = prefs.wallIndex();
        if (i < 0 || i >= WALL_NAMES.length) i = 0;
        return WALL_NAMES[i];
    }

    private void showWallpaperSheet(View origin) {
        final Sheet sheet = Sheet.create(this).title("壁纸").origin(origin);
        LinearLayout box = column();
        for (int rowIdx = 0; rowIdx < 2; rowIdx++) {
            LinearLayout r = row();
            r.setPadding(0, 0, 0, dp(10));
            for (int colIdx = 0; colIdx < 4; colIdx++) {
                final int idx = rowIdx * 4 + colIdx;
                FrameLayout item = new FrameLayout(this);
                item.setClipToOutline(true);
                GradientDrawable bgd = new GradientDrawable();
                bgd.setColor(0x22000000);
                bgd.setCornerRadius(dp(16));
                if (prefs.wallUri().isEmpty() && prefs.wallIndex() == idx) {
                    bgd.setColor(0x00000000);
                    bgd.setStroke(dp(2), Ui.GREEN);
                }
                item.setBackground(bgd);
                ImageView iv = new ImageView(this);
                iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
                Bitmap thumb = decodeSampledResource(WALLS[idx], dp(120), dp(220));
                iv.setImageBitmap(thumb);
                item.addView(iv, new FrameLayout.LayoutParams(MATCH, MATCH));
                if (prefs.wallUri().isEmpty() && prefs.wallIndex() == idx) {
                    View border = new View(this);
                    GradientDrawable bd = new GradientDrawable();
                    bd.setColor(0x00000000);
                    bd.setCornerRadius(dp(16));
                    bd.setStroke(dp(2), Ui.GREEN);
                    border.setBackground(bd);
                    item.addView(border, new FrameLayout.LayoutParams(MATCH, MATCH));
                }
                TextView name = Ui.text(this, WALL_NAMES[idx], 11,
                        prefs.wallIndex() == idx && prefs.wallUri().isEmpty() ? Ui.GREEN : Ui.SUB, false);
                name.setGravity(Gravity.CENTER);
                FrameLayout.LayoutParams nlp = new FrameLayout.LayoutParams(MATCH, WRAP);
                nlp.gravity = Gravity.BOTTOM;
                name.setBackgroundColor(0x33000000);
                item.addView(name, nlp);
                item.setOnClickListener(new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                        prefs.setWallIndex(idx);
                        prefs.setPage(2);
                        sheet.dismiss();
                        recreate();
                    }
                });
                LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(0, dp(150), 1f);
                if (colIdx > 0) ilp.leftMargin = dp(8);
                r.addView(item, ilp);
            }
            box.addView(r);
        }

        LinearLayout pick = row();
        pick.setPadding(0, dp(10), 0, dp(6));
        pick.addView(Ui.icon(this, R.drawable.ic_image, 18, Ui.SUB),
                new LinearLayout.LayoutParams(dp(18), dp(18)));
        TextView t = Ui.text(this, "从相册选择封面", 15, Ui.TEXT, false);
        t.setPadding(dp(8), 0, 0, 0);
        pick.addView(t, new LinearLayout.LayoutParams(0, WRAP, 1f));
        pick.addView(Ui.icon(this, R.drawable.ic_chevron, 16, Ui.TERTIARY),
                new LinearLayout.LayoutParams(dp(16), dp(16)));
        pick.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                sheet.dismiss();
                pickImage();
            }
        });
        box.addView(pick);

        sheet.content(box);
        sheet.cancel(new Runnable() { @Override public void run() { sheet.dismiss(); } });
        sheet.show();
    }

    private void pickImage() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("image/*");
        try { startActivityForResult(i, REQ_IMAGE); }
        catch (Exception e) { toast("没有可用的相册应用"); }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_IMAGE && res == RESULT_OK && data != null && data.getData() != null) {
            Uri u = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(u,
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Exception ignored) { }
            prefs.setWallUri(u.toString());
            prefs.setPage(2);
            recreate();
        }
    }

    // ------------------------------------------------------------------ 通知

    private void createChannel() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        NotificationChannel ch = new NotificationChannel(
                "esp32", "设备通知", NotificationManager.IMPORTANCE_DEFAULT);
        ch.setDescription("指令回执与设备上线提醒");
        nm.createNotificationChannel(ch);
    }

    private void askNotificationPermission() {
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission("android.permission.POST_NOTIFICATIONS")
                != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, REQ_NOTIF);
        }
    }

    private void notifyNow(String title, String text) {
        if (!notifyOn) return;
        NotificationManager nm = getSystemService(NotificationManager.class);
        Intent i = new Intent(this, MainActivity.class);
        PendingIntent pi = PendingIntent.getActivity(this, 0, i,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification.Builder b = new Notification.Builder(this, "esp32")
                .setSmallIcon(R.drawable.ic_stat)
                .setContentTitle(title)
                .setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text))
                .setAutoCancel(true)
                .setContentIntent(pi);
        nm.notify(notifId++, b.build());
    }

    private void toast(String s) {
        Toast.makeText(this, s, Toast.LENGTH_SHORT).show();
    }
}
