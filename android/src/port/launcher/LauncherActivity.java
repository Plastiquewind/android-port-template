package port.launcher;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.res.AssetManager;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Callable;

/** The game's launcher: its distributions and their files (a folder, a ZIP to unpack or to play
 *  from), the renderer, options, textures, unneeded files, updates and the port's version. Built
 *  from port.json; the game's own code joins through PortHooks and Launch. */
public final class LauncherActivity extends Activity {
    static final String EXTRA_SHOW = "launcher.show";
    static volatile boolean visible;
    private static final int ASK_FOLDER = 1, ASK_ZIP = 2, ASK_TARGET = 3, ASK_PERMISSION = 4, ASK_DRIVER = 5;
    /** startTextures: the originals a conversion replaced go (TextureBackend.removeOriginals). */
    private static final int TEX_REMOVE_ORIGINALS = -1;
    /** How often the renderer card looks again while the driver check runs. */
    private static final long PROBE_POLL_MS = 400;

    private interface Done<T> { void accept(T value); }

    private final Handler handler = new Handler(Looper.getMainLooper());
    private Ui ui;
    private Spec spec;
    private PortHooks hooks;
    private Spec.Distribution selected, pendingPlay;
    private Gpu gpu;
    private String busy;
    private int busySection = Texts.GAME_FILES;
    private boolean texturesExpanded;
    private boolean checking;
    private boolean initializing = true, autoLaunchPending, playRequestedPending;
    private TextureBackend textures;
    private TextureBackend.Scan textureScan;
    private boolean textureScanning;
    private long textureEpoch;
    private String textureSource;
    private volatile String lastError = "";
    private Object backCallback;
    /** A job waiting for the answer to the notification permission, asked just before it starts. */
    private Work.Job pendingJob;

    /* An archive read and waiting for the player's decision (or a target folder). */
    private Zip pendingZip;
    private Uri pendingUri;
    private File pendingFile;
    private List<Install.ArchivePart> pendingPlan;

    private LinearLayout permissions, distributions, files, renderer, texturesBox, space, update, about, work;
    /* Pages (the sidebar's list, one shown at a time): game, display & graphics, controls, diagnostics, about.
       Each option goes on the page port.json names (Spec.Option.page); the sidebar keeps Play (or Return) at its
       foot. */
    private static final String[] PAGES = {"game", "display", "controls", "diagnostics", "about"};
    private static final int PAGE_DIAGNOSTICS = 3;
    private static final int[] PAGE_TITLES = {Texts.PAGE_GAME, Texts.PAGE_DISPLAY, Texts.PAGE_CONTROLS, Texts.PAGE_DIAGNOSTICS,
        Texts.PAGE_ABOUT};
    private final LinearLayout[] pages = new LinearLayout[PAGES.length], optionPages = new LinearLayout[PAGES.length];
    private LinearLayout nav, playBox;
    private ScrollView pageScroll;
    private int page;
    private String navShown = "";
    private final Map<Integer, TextView> notes = new HashMap<>();
    private final Map<Integer, LinearLayout> notices = new HashMap<>();
    private TextView workTitle, workText, workStop;
    private ProgressBar workBar;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        spec = Spec.get(this);
        hooks = PortHooks.of(this);
        String last = State.get(this, State.CHOICES, "last", "");
        lastError = State.get(this, State.CHOICES, "lastError", "");
        String requested = getIntent().getStringExtra(Launch.EXTRA_DISTRIBUTION);
        selected = spec.distribution(requested != null ? requested : last);
        if (selected == null) selected = spec.distributions.get(0);
        autoLaunchPending = state == null && Work.current == null;
        playRequestedPending = state == null && getIntent().getBooleanExtra(Launch.EXTRA_PLAY, false);
        ui = new Ui(this);
        if (state != null) {
            texturesExpanded = state.getBoolean("texturesExpanded");
            page = Math.max(0, Math.min(PAGES.length - 1, state.getInt("page", 0)));
            lastError = state.getString("lastError", lastError);
        }
        build();
        if (Build.VERSION.SDK_INT >= 33) {
            android.window.OnBackInvokedCallback back = this::finish;
            backCallback = back;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, back);
        }
        Work.WorkService.channel(this);
        note(Texts.GAME_FILES, Texts.t(this, Texts.CHECKING), false);
        Spec.Distribution initial = selected;
        background(() -> {
            Launch.migrate(this, hooks);
            return !Work.busy() && recover();
        }, interrupted -> {
            initializing = false;
            if (selected == initial && requested == null) {
                Spec.Distribution migrated = spec.distribution(State.get(this, State.CHOICES, "last", ""));
                if (migrated != null) selected = migrated;
            }
            note(Texts.GAME_FILES, interrupted ? Texts.t(this, Texts.INTERRUPTED) : null, false);
            if (!launchWhenReady()) refresh();
        }, failure -> {
            initializing = false;
            autoLaunchPending = playRequestedPending = false;
            note(Texts.GAME_FILES, Texts.failure(this, Failure.of(failure)), true);
            refresh();
        });
        background(() -> Gpu.get(this), found -> {
            gpu = found;
            if (!launchWhenReady()) refresh(Texts.PLAY, Texts.RENDERER, Texts.TEXTURES);
        }, null);
        checkDrivers();
        if (Updates.due(this)) checkUpdates(false);
    }

    @Override public void onUserInteraction() {
        super.onUserInteraction();
        autoLaunchPending = playRequestedPending = false;
    }

    private boolean launchWhenReady() {
        if (initializing || (gpu == null && needsGpu(selected))) return false;
        boolean automatic = autoLaunchPending;
        autoLaunchPending = false;
        if (automatic && autoLaunch()) return true;
        if (playRequestedPending) {
            playRequestedPending = false;
            playRequested();
        }
        return isFinishing();
    }

    private boolean idle() { return !initializing && busy == null && !Work.busy(); }

    private boolean needsGpu(Spec.Distribution d) {
        return d.renderers.size() > 1 || (d.renderers.size() == 1 && spec.mode(d.renderers.get(0)).vulkanKind());
    }

    /** The game asked for this distribution (Launch.openLauncher with play: its own "switch game"
     *  menu): it starts as its Play button would start it, or the launcher shows what it lacks. */
    private void playRequested() {
        if (isFinishing() || isDestroyed() || busy != null || Work.busy()) return;
        if (Launch.running(this, selected)) {
            Launch.resume(this, selected);
            finish();
        } else if (Launch.present(this, selected) && ready(selected)) {
            play(selected);
        }
    }

    /** Redraws the renderer card until the driver check (process :probe) reports. */
    private final Runnable probeWatch = new Runnable() {
        @Override public void run() {
            boolean running = Probe.running(LauncherActivity.this);
            refreshRenderer();
            refreshTextures(idle());
            refreshDistributions(idle());
            if (running) handler.postDelayed(this, PROBE_POLL_MS);
        }
    };

    /** The icon goes straight into the last game when this build's last start of it reached its
     *  first frame (port.json "autoLaunch"); a start that crashed opens the launcher instead. */
    private boolean autoLaunch() {
        if (!spec.autoLaunch || getIntent().getBooleanExtra(EXTRA_SHOW, false) || Work.busy()) return false;
        if (Launch.running(this, selected)) {
            /* The game runs (in a task of its own): back to it, no new start record, which would
               make its earlier first frame look missing. */
            Launch.resume(this, selected);
            finish();
            return true;
        }
        java.util.Properties launch = State.read(this, State.launch(selected.id));
        if (!"1".equals(launch.getProperty("reached")) || !Launch.build(this).equals(launch.getProperty("build"))) return false;
        if (!ready(selected) || (needsAllFiles() && !Storage.allFiles(this))) return false;
        try {
            Launch.start(this, selected, effectiveRenderer(selected), hooks);
        } catch (ActivityNotFoundException e) {
            return false;
        }
        finish();
        return true;
    }

    private String effectiveRenderer(Spec.Distribution d) {
        if (d.renderers.isEmpty()) return null;
        if (!needsGpu(d)) return d.renderers.get(0);
        if (gpu == null) return null;
        List<Renderers.Status> statuses = Renderers.evaluate(this, spec, d, gpu, convertedTextures());
        String explicit = Renderers.explicitChoice(this, spec, d, hooks);
        return Renderers.effective(spec.defaultMode, statuses, explicit != null ? explicit : spec.defaultMode, explicit != null);
    }

    /** Files of a part the game also needs now, by its own settings (PortHooks.missing). */
    private List<String> extraMissing(Spec.Distribution d, Spec.Part p) {
        if (!Install.mount(this, d, p).isEmpty()) return new ArrayList<>();
        try {
            List<String> extra = hooks.missing(this, d.id, p.id, Install.folder(this, spec, d, p));
            return extra != null ? extra : new ArrayList<>();
        } catch (RuntimeException e) {
            android.util.Log.w("Launcher", "hooks missing: " + e);
            return new ArrayList<>();
        }
    }

    /** Everything the distribution's game checks before it starts is in place. */
    private boolean ready(Spec.Distribution d) {
        if (!Install.ready(this, spec, d)) return false;
        for (Spec.Part p : d.parts) if (!extraMissing(d, p).isEmpty()) return false;
        return true;
    }

    /** What the part lacks: port.json's required paths, then the game's own (PortHooks.missing). */
    private List<String> missing(Spec.Distribution d, Spec.Part p) {
        List<String> missing = new ArrayList<>(Install.missing(p, Install.folder(this, spec, d, p)));
        if (missing.isEmpty()) missing.addAll(extraMissing(d, p));
        return missing;
    }

    @Override protected void onResume() {
        super.onResume();
        if (ui == null) return;
        visible = true;
        textureScan = null;
        refresh();
        if (Work.current != null) { handler.removeCallbacks(watcher); handler.post(watcher); }
        checkDrivers();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && ui != null) checkDrivers();
    }

    /** Starts the driver check unless it has a report or runs; a start the system refused while the
     *  launcher was in the background is tried again here, once the launcher is in the foreground. */
    private void checkDrivers() {
        Probe.start(this, spec);
        if (Probe.running(this)) {
            handler.removeCallbacks(probeWatch);
            handler.postDelayed(probeWatch, PROBE_POLL_MS);
        }
    }

    @Override protected void onPause() {
        visible = false;
        super.onPause();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("texturesExpanded", texturesExpanded);
        state.putInt("page", page);
        state.putString("lastError", lastError);
    }

    @Override protected void onDestroy() {
        handler.removeCallbacks(watcher);
        handler.removeCallbacks(probeWatch);
        if (Build.VERSION.SDK_INT >= 33 && backCallback != null)
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback((android.window.OnBackInvokedCallback) backCallback);
        if (!isChangingConfigurations()) dropPending();
        super.onDestroy();
    }

    /* ---------------------------------------------------------------- UI */

    private void build() {
        FrameLayout root = new FrameLayout(this);
        root.setBackground(ui.backdrop());
        boolean wide = ui.wide();
        for (int i = 0; i < PAGES.length; ++i) {
            pages[i] = column();
            TextView title = ui.label(Texts.t(this, PAGE_TITLES[i]), 24, ui.text);
            title.setTypeface(ui.titleFont);
            title.setPadding(ui.dp(4), ui.dp(4), 0, 0);
            pages[i].addView(title);
        }
        LinearLayout game = pages[0], display = pages[1], aboutPage = pages[4];
        update = holder(game);
        permissions = holder(game);
        work = column();
        workTitle = ui.heading("");
        work.addView(workTitle);
        workBar = ui.progress();
        work.addView(workBar, new LinearLayout.LayoutParams(-1, ui.dp(8)));
        workText = ui.label("", 13, ui.text);
        work.addView(workText);
        workStop = ui.button(Texts.t(this, Texts.STOP), Ui.SECONDARY, this::askStop);
        work.addView(ui.buttons(workStop));
        work.setVisibility(View.GONE);
        distributions = holder(game);
        files = holder(game);
        texturesBox = holder(game);
        space = holder(game);
        renderer = holder(display);
        for (int i = 0; i < PAGES.length; ++i) optionPages[i] = holder(pages[i]);
        about = holder(aboutPage);
        nav = new LinearLayout(this);
        nav.setOrientation(wide ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        playBox = column();
        /* The pages, one shown at a time, in a scrolling column of a readable width. */
        LinearLayout content = new LinearLayout(this) {
            @Override protected void onMeasure(int w, int h) {
                int max = ui.dp(900);
                if (MeasureSpec.getSize(w) > max) w = MeasureSpec.makeMeasureSpec(max, MeasureSpec.EXACTLY);
                super.onMeasure(w, h);
            }
        };
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(ui.dp(wide ? 20 : 16), ui.dp(12), ui.dp(wide ? 20 : 16), ui.dp(24));
        if (!wide) {
            /* A narrow screen: the header, Play, the page list as a row, then the page. */
            content.addView(header());
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
            lp.topMargin = ui.dp(12);
            content.addView(playBox, lp);
            android.widget.HorizontalScrollView row = new android.widget.HorizontalScrollView(this);
            row.setHorizontalScrollBarEnabled(false);
            row.addView(nav);
            lp = new LinearLayout.LayoutParams(-1, -2);
            lp.topMargin = ui.dp(12);
            content.addView(row, lp);
        }
        for (LinearLayout p : pages) content.addView(p, new LinearLayout.LayoutParams(-1, -2));
        pageScroll = new ScrollView(this);
        pageScroll.setFillViewport(true);
        pageScroll.addView(content, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER_HORIZONTAL));
        if (wide) {
            LinearLayout frame = new LinearLayout(this);
            frame.setPadding(ui.dp(16), ui.dp(12), 0, ui.dp(12));
            frame.addView(sidebar(), new LinearLayout.LayoutParams(ui.dp(240), -1));
            frame.addView(pageScroll, new LinearLayout.LayoutParams(0, -1, 1));
            root.addView(frame, new FrameLayout.LayoutParams(-1, -1));
        } else {
            root.addView(pageScroll, new FrameLayout.LayoutParams(-1, -1));
        }
        showPage(page);
        setContentView(root);
        ui.edgeToEdge(root);
    }

    /** The sidebar: the game's icon, name and version, the page list, and Play (or Return) at its foot. */
    private View sidebar() {
        LinearLayout bar = column();
        bar.setPadding(ui.dp(14), ui.dp(14), ui.dp(14), ui.dp(14));
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(ui.card);
        bg.setCornerRadius(ui.dp(16));
        bg.setStroke(ui.dp(1), ui.cardStroke);
        bar.setBackground(bg);
        LinearLayout head = new LinearLayout(this);
        head.setGravity(Gravity.CENTER_VERTICAL);
        ImageView icon = new ImageView(this);
        icon.setImageDrawable(getApplicationInfo().loadIcon(getPackageManager()));
        head.addView(icon, new LinearLayout.LayoutParams(ui.dp(44), ui.dp(44)));
        LinearLayout names = column();
        names.setPadding(ui.dp(10), 0, 0, 0);
        TextView title = ui.label(Texts.of(this, spec.title), 18, ui.text);
        title.setTypeface(ui.titleFont);
        names.addView(title);
        // The narrow sidebar names the version alone (one line); the About page adds the build.
        names.addView(ui.label(Texts.fmt(this, Texts.VERSION, Updates.installedName(this)), 11, ui.accent));
        head.addView(names, new LinearLayout.LayoutParams(0, -2, 1));
        bar.addView(head);
        ScrollView list = new ScrollView(this);
        list.setVerticalScrollBarEnabled(false);
        list.addView(nav, new FrameLayout.LayoutParams(-1, -2));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, 0, 1);
        lp.topMargin = ui.dp(10);
        bar.addView(list, lp);
        bar.addView(playBox, new LinearLayout.LayoutParams(-1, -2));
        return bar;
    }

    /** Shows one page; the sidebar marks it. */
    private void showPage(int index) {
        page = index;
        for (int i = 0; i < pages.length; ++i) pages[i].setVisibility(i == index ? View.VISIBLE : View.GONE);
        if (pageScroll != null) pageScroll.scrollTo(0, 0);
        navShown = "";
        refreshNav();
    }

    /** A page is listed while it has something to show (the game and about pages always do). */
    private boolean pageHasContent(int index) {
        if (index == 0 || index == PAGES.length - 1) return true;
        LinearLayout p = pages[index];
        for (int i = 1; i < p.getChildCount(); ++i) {
            View child = p.getChildAt(i);
            if (child instanceof LinearLayout && ((LinearLayout) child).getChildCount() > 0) return true;
        }
        return false;
    }

    /** The page list, rebuilt only when what it shows changes, so a focused entry keeps its focus. */
    private void refreshNav() {
        if (nav == null) return;
        StringBuilder key = new StringBuilder().append(page).append(':');
        for (int i = 0; i < PAGES.length; ++i) key.append(pageHasContent(i) ? '1' : '0');
        if (key.toString().equals(navShown)) return;
        navShown = key.toString();
        if (page != 0 && !pageHasContent(page)) { showPage(0); return; }
        boolean wide = ui.wide();
        nav.removeAllViews();
        for (int i = 0; i < PAGES.length; ++i) {
            if (!pageHasContent(i)) continue;
            final int index = i;
            TextView item = ui.label(Texts.t(this, PAGE_TITLES[i]), wide ? 16 : 15, i == page ? ui.text : ui.muted);
            item.setTypeface(i == page ? ui.bold : ui.regular);
            item.setGravity(Gravity.CENTER_VERTICAL);
            item.setMinHeight(ui.dp(44));
            item.setPadding(ui.dp(14), 0, ui.dp(14), 0);
            item.setTag("page:" + PAGES[i]);
            android.graphics.drawable.GradientDrawable shape = new android.graphics.drawable.GradientDrawable();
            shape.setCornerRadius(ui.dp(12));
            shape.setColor(i == page ? ui.cell : android.graphics.Color.TRANSPARENT);
            if (i == page) shape.setStroke(ui.dp(2), ui.accent);
            android.graphics.drawable.GradientDrawable mask = new android.graphics.drawable.GradientDrawable();
            mask.setCornerRadius(ui.dp(12));
            mask.setColor(android.graphics.Color.WHITE);
            item.setBackground(new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(0x30FFFFFF), shape, mask));
            item.setFocusable(true);
            item.setOnClickListener(v -> { if (index != page) showPage(index); });
            LinearLayout.LayoutParams lp = wide ? new LinearLayout.LayoutParams(-1, -2) : new LinearLayout.LayoutParams(-2, -2);
            if (nav.getChildCount() > 0) { if (wide) lp.topMargin = ui.dp(4); else lp.leftMargin = ui.dp(6); }
            nav.addView(item, lp);
        }
    }

    private LinearLayout column() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        return c;
    }

    private LinearLayout holder(LinearLayout parent) {
        LinearLayout h = column();
        parent.addView(h, new LinearLayout.LayoutParams(-1, -2));
        return h;
    }

    private TextView message(int section) {
        TextView view = notes.get(section);
        if (view == null) {
            view = ui.label("", 14, ui.accent);
            view.setVisibility(View.GONE);
            view.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
            notes.put(section, view);
        }
        return view;
    }

    private static void attach(LinearLayout parent, View view) {
        if (view.getParent() != null) ((ViewGroup) view.getParent()).removeView(view);
        parent.addView(view);
    }

    private LinearLayout notice(int section) {
        LinearLayout box = notices.get(section);
        if (box == null) {
            box = column();
            box.addView(message(section));
            notices.put(section, box);
        }
        return box;
    }

    private String textureState() {
        if (textureScan == null || textureScanning || !textureSourceKey().equals(textureSource)) return Texts.t(this, Texts.CHECKING);
        if (textureScan.failure != null) return Texts.t(this, Texts.TEX_CHECK_FAILED);
        return textureScan.converted == 0 ? Texts.t(this, Texts.TEX_ORIGINALS)
            : Texts.fmt(this, Texts.TEX_STATUS, textureScan.converted == TextureBackend.ASTC ? "ASTC" : "ETC2");
    }

    /** Status stays outside the folding body, so progress and results remain visible. */
    private LinearLayout section(LinearLayout parent, int title) {
        LinearLayout card = ui.card(parent);
        /* Only the textures card folds; Game files is an open card on its own page. */
        boolean folded = title == Texts.TEXTURES, expanded = !folded || texturesExpanded;
        if (folded) {
            Boolean dxt = dxtSupport();
            String support = Texts.t(this, dxt == null ? Texts.TEX_DXT_UNKNOWN : dxt ? Texts.TEX_DXT_YES : Texts.TEX_DXT_NO);
            card.addView(ui.foldHeading(Texts.t(this, title), support,
                dxt == null ? ui.muted : dxt ? ui.good : Ui.WARNING, expanded, on -> {
                    texturesExpanded = on;
                    refresh(title);
                }));
        } else card.addView(ui.heading(Texts.t(this, title)));
        if (title == Texts.TEXTURES) card.addView(ui.label(textureState(), 13, ui.muted));
        LinearLayout body = column();
        Work.Job job = Work.current;
        boolean working = job != null && !job.finished && job.section == title;
        body.setVisibility((!folded || expanded) && !working && !(busy != null && busySection == title) ? View.VISIBLE : View.GONE);
        card.addView(body);
        attach(card, notice(title));
        if (working) {
            attach(card, work);
            work.setVisibility(View.VISIBLE);
        }
        return body;
    }

    private Boolean dxtSupport() {
        if (gpu == null) return null;
        Spec.Mode mode = spec.mode(effectiveRenderer(selected));
        if (mode != null && mode.vulkanKind()) {
            Map<String, String> report = Probe.report(this);
            String bc = report == null ? null : report.get(("turnip".equals(mode.kind) ? "turnip" : "stock") + ".bc");
            return bc == null ? null : "111".equals(bc);
        }
        return gpu.probed ? gpu.s3tc : null;
    }

    private View header() {
        LinearLayout head = new LinearLayout(this);
        head.setGravity(Gravity.CENTER_VERTICAL);
        ImageView icon = new ImageView(this);
        icon.setImageDrawable(getApplicationInfo().loadIcon(getPackageManager()));
        head.addView(icon, new LinearLayout.LayoutParams(ui.dp(60), ui.dp(60)));
        LinearLayout names = column();
        names.setPadding(ui.dp(14), 0, 0, 0);
        TextView title = ui.label(Texts.of(this, spec.title), 25, ui.text);
        title.setTypeface(ui.titleFont);
        names.addView(title);
        String subtitle = Texts.of(this, spec.subtitle);
        if (!subtitle.isEmpty()) names.addView(ui.label(subtitle, 14, ui.muted));
        names.addView(ui.label(versionLine(), 12, ui.accent));
        head.addView(names, new LinearLayout.LayoutParams(0, -2, 1));
        return head;
    }

    /** "v0.7.0-touch · build 2d965db7": what the player reports. The version code stays out: a port may
     *  continue an earlier numbering (lowering it would need an uninstall, which deletes the saves in the app's folder). */
    private String versionLine() {
        StringBuilder line = new StringBuilder(Texts.fmt(this, Texts.VERSION, Updates.installedName(this)));
        String commit = spec.buildText("commit");
        if (!commit.isEmpty()) line.append(" · ").append(Texts.fmt(this, Texts.BUILD, commit));
        return line.toString();
    }

    private void refresh() {
        refresh(Texts.PERM_FILES, Texts.PLAY, Texts.GAME_FILES, Texts.RENDERER, Texts.OPTIONS,
            Texts.TEXTURES, Texts.SPACE, Texts.UPDATE_AVAILABLE, Texts.ABOUT);
    }

    private LinearLayout group(int section) {
        switch (section) {
        case Texts.PERM_FILES: return permissions;
        case Texts.PLAY: return distributions;
        case Texts.GAME_FILES: return files;
        case Texts.RENDERER: return renderer;
        case Texts.OPTIONS: return optionPages[page];
        case Texts.TEXTURES: return texturesBox;
        case Texts.SPACE: return space;
        case Texts.UPDATE_AVAILABLE: return update;
        default: return about;
        }
    }

    private void refresh(int... sections) {
        if (ui == null) return;
        boolean idle = idle();
        for (int section : sections) {
            View focused = group(section).findFocus();
            Object tag = focused != null ? focused.getTag() : null;
            switch (section) {
            case Texts.PERM_FILES: refreshPermissions(); break;
            case Texts.PLAY: refreshDistributions(idle); break;
            case Texts.GAME_FILES: {
                refreshFiles(idle);
                break;
            }
            case Texts.RENDERER: refreshRenderer(); break;
            case Texts.OPTIONS: refreshOptions(); break;
            case Texts.TEXTURES: refreshTextures(idle); break;
            case Texts.SPACE: refreshSpace(idle); break;
            case Texts.UPDATE_AVAILABLE: refreshUpdate(); break;
            case Texts.ABOUT: refreshAbout(); break;
            }
            if (tag != null) {
                View next = group(section).findViewWithTag(tag);
                if (next != null) next.requestFocus();
            }
        }
        refreshNav();
    }

    private void note(String text, boolean error) {
        note(Texts.GAME_FILES, text, error);
    }

    private void note(int section, String text, boolean error) {
        TextView view = message(section);
        boolean unchanged = (text == null ? view.getVisibility() == View.GONE : text.contentEquals(view.getText()))
            && view.getCurrentTextColor() == (error ? ui.error : ui.accent);
        view.setVisibility(text == null ? View.GONE : View.VISIBLE);
        view.setText(text);
        view.setTextColor(error ? ui.error : ui.accent);
        LinearLayout box = notice(section);
        if (unchanged) return;
        while (box.getChildCount() > 1) box.removeViewAt(1);
        if (!error || text == null) return;
        if (!text.equals(lastError)) {
            lastError = text;
            background(() -> State.update(this, State.CHOICES, values -> values.setProperty("lastError", lastError)), saved -> { }, null);
        }
        List<TextView> actions = new ArrayList<>();
        if (section == Texts.GAME_FILES) {
            actions.add(recoveryButton(Texts.FOLDER, () -> pick(Pickers.FOLDER, ASK_FOLDER, spec.storageRoot())));
            actions.add(recoveryButton(Texts.OTHER_ARCHIVE, () -> pick(Pickers.ZIP, ASK_ZIP, null)));
        } else if (section == Texts.TEXTURES) {
            actions.add(recoveryButton(Texts.RETRY_CHECK, this::rescanTextures));
        } else if (section == Texts.SPACE) {
            actions.add(recoveryButton(Texts.RETRY_CHECK, this::scanCleanup));
        } else if (section == Texts.ABOUT) {
            if (text.equals(Texts.t(this, Texts.E_CLIPBOARD)))
                actions.add(ui.button(Texts.t(this, Texts.COPY_DIAGNOSTICS), Ui.SECONDARY, this::copyDiagnostics));
            else if (spec.updates) actions.add(ui.button(Texts.t(this, Texts.RETRY_CHECK), Ui.SECONDARY, () -> checkUpdates(true)));
        }
        if (!actions.isEmpty()) box.addView(ui.buttons(actions.toArray(new TextView[0])));
    }

    private TextView recoveryButton(int title, Runnable action) {
        return ui.button(Texts.t(this, title), Ui.SECONDARY, () -> { if (idle()) action.run(); });
    }

    private void rescanTextures() {
        if (!idle() || textureScanning) return;
        textureScan = null;
        note(Texts.TEXTURES, null, false);
        refresh(Texts.TEXTURES, Texts.RENDERER);
    }

    private void error(String text) {
        note(text, true);
    }

    private void setBusy(String what) {
        setBusy(what == null ? busySection : Texts.GAME_FILES, what);
    }

    private void setBusy(int section, String what) {
        busySection = section;
        busy = what;
        note(section, what, false);
        refresh(Texts.PLAY, Texts.GAME_FILES, Texts.TEXTURES, Texts.SPACE);
        if (section == Texts.RENDERER) refresh(Texts.RENDERER);
    }

    /** Runs work off the UI thread and hands its result (or failure) back to it. */
    private <T> void background(Callable<T> work, Done<T> done, Done<Throwable> failed) {
        new Thread(() -> {
            T result = null;
            Throwable error = null;
            try { result = work.call(); } catch (Throwable e) { error = e; }
            final T value = result;
            final Throwable problem = error;
            handler.post(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (problem == null) done.accept(value);
                else if (failed != null) failed.accept(problem);
                else android.util.Log.w("Launcher", "background: " + problem, problem);
            });
        }, "launcher-ui").start();
    }

    /* ------------------------------------------------------- permissions */

    private boolean needsAllFiles() {
        if (!spec.allFilesAccess) return false;
        for (Spec.Distribution d : spec.distributions)
            for (Spec.Part p : d.parts) if (!Storage.own(this, Install.folder(this, spec, d, p))) return true;
        return false;
    }

    private void refreshPermissions() {
        permissions.removeAllViews();
        if (needsAllFiles() && !Storage.allFiles(this)) {
            LinearLayout card = ui.card(permissions);
            card.addView(ui.label(Texts.t(this, Texts.PERM_FILES), 15, ui.text));
            card.addView(ui.buttons(ui.button(Texts.t(this, Texts.ALLOW), Ui.SECONDARY, () -> Storage.requestAllFiles(this, ASK_PERMISSION))));
        }
        if (spec.localNetwork && !Storage.granted(this, Storage.LOCAL_NETWORK)) {
            LinearLayout card = ui.card(permissions);
            card.addView(ui.label(Texts.t(this, Texts.PERM_LAN), 15, ui.text));
            card.addView(ui.buttons(ui.button(Texts.t(this, Texts.ALLOW), Ui.SECONDARY,
                () -> requestPermissions(new String[] {Storage.LOCAL_NETWORK}, ASK_PERMISSION))));
        }
    }

    @Override public void onRequestPermissionsResult(int request, String[] names, int[] results) {
        super.onRequestPermissionsResult(request, names, results);
        Spec.Distribution next = pendingPlay;
        Work.Job job = pendingJob;
        pendingPlay = null;
        pendingJob = null;
        /* The start or the work goes on whatever the answer. */
        if (job != null) runJob(job);
        else if (next != null) play(next);
        else refresh();
    }

    /** Whether a permission is still to be asked once per install (the system's dialog then follows
     *  the launcher's own explanation): the local network for LAN games, notifications for long work. */
    private boolean unasked(String permission, String key) {
        return Storage.known(this, permission) && !Storage.granted(this, permission)
            && !"1".equals(State.get(this, State.CHOICES, key, "0"));
    }

    private void askOnce(String permission, String key) {
        if (!unasked(permission, key)) return;
        State.put(this, State.CHOICES, key, "1");
        requestPermissions(new String[] {permission}, ASK_PERMISSION);
    }

    /** Notifications are asked right before the first long work, from its confirmation. */
    private boolean notificationsUnasked() {
        return Build.VERSION.SDK_INT >= 33 && unasked(Storage.NOTIFICATIONS, "asked.notifications");
    }

    /** The confirmation's text, with the reason for the notification request that follows it. */
    private String withNotificationNote(String text) {
        return notificationsUnasked() ? text + "\n\n" + Texts.t(this, Texts.PERM_NOTIFY) : text;
    }

    /* ----------------------------------------------------- distributions */

    private void refreshDistributions(boolean idle) {
        distributions.removeAllViews();
        playBox.removeAllViews();
        for (Spec.Distribution d : spec.distributions) {
            LinearLayout card = ui.card(distributions);
            boolean chosen = d == selected && spec.distributions.size() > 1;
            TextView title = ui.label(Texts.of(this, d.title) + (d.version.isEmpty() ? "" : "  " + d.version), 18,
                chosen ? ui.accent : ui.text);
            title.setTypeface(ui.bold);
            card.addView(title);
            if (d == selected) attach(card, notice(Texts.PLAY));
            /* By the package manager: loading the game's class here would load its native library. */
            boolean present = Launch.present(this, d);
            boolean access = !needsAllFiles() || Storage.allFiles(this);
            boolean ready = !initializing && present && access && ready(d);
            boolean running = Launch.running(this, d);
            String status;
            if (!present) status = Texts.t(this, Texts.NOT_IN_BUILD);
            else if (initializing || (gpu == null && needsGpu(d))) status = Texts.t(this, Texts.CHECKING);
            else if (ready) status = Texts.t(this, Texts.READY);
            else if (!access) status = Texts.t(this, Texts.NEEDS_FILES_ACCESS);
            else status = Texts.fmt(this, Texts.MISSING, missingSummary(d));
            card.addView(ui.label(status, 13, ready ? ui.good : ui.muted));
            if (present && access && !initializing && !ready && !running) {
                TextView choose = ui.button(Texts.t(this, Texts.FOLDER), Ui.SECONDARY, () -> {
                    selected = d;
                    textureScan = null;
                    refresh(Texts.PLAY, Texts.GAME_FILES, Texts.RENDERER, Texts.OPTIONS, Texts.TEXTURES, Texts.SPACE);
                    pick(Pickers.FOLDER, ASK_FOLDER, spec.storageRoot());
                });
                TextView retry = recoveryButton(Texts.RETRY_CHECK,
                    () -> refresh(Texts.PERM_FILES, Texts.PLAY, Texts.GAME_FILES, Texts.TEXTURES, Texts.SPACE));
                Ui.enable(choose, idle);
                Ui.enable(retry, idle);
                card.addView(ui.buttons(choose, retry));
            }
            String refused = running ? null : Launch.refusal(this, d);
            String failed = running ? null : Renderers.failed(this, d);
            if (refused != null) {
                card.addView(ui.label(Texts.fmt(this, Texts.REFUSED, refused), 13, ui.error));
            } else if (failed != null) {
                String exit = Launch.lastExit(this, d);
                String because = exit != null ? Texts.fmt(this, Texts.LAST_EXIT, exit) : "";
                Spec.Mode mode = spec.mode(failed), fallback = spec.mode(spec.defaultMode);
                card.addView(ui.label(failed.isEmpty() || failed.equals(spec.defaultMode)
                    ? Texts.fmt(this, Texts.N_FAILED_DEFAULT, because)
                    : Texts.fmt(this, Texts.N_FAILED, mode != null ? mode.title : failed, because,
                        fallback != null ? fallback.title : spec.defaultMode), 13, ui.error));
            }
            if (d == selected) {
                /* Play (or Return) of the chosen game: at the sidebar's foot, on every page. */
                TextView play = ui.button(Texts.t(this, running ? Texts.RETURN : Texts.PLAY), Ui.PRIMARY, d.theme,
                    () -> { if (running) Launch.resume(this, d); else play(d); });
                play.setMinHeight(ui.dp(60));
                playBox.addView(play, new LinearLayout.LayoutParams(-1, -2));
                Ui.enable(play, idle && (ready || running) && (running || gpu != null || !needsGpu(d)));
                if (ready && !running) ui.attention(play, true);
            }
            if (idle && spec.distributions.size() > 1) card.setOnClickListener(v -> {
                if (selected != d) {
                    note(Texts.PLAY, null, false);
                    textureScan = null;
                    note(Texts.TEXTURES, null, false);
                }
                selected = d;
                refresh(Texts.PLAY, Texts.GAME_FILES, Texts.RENDERER, Texts.OPTIONS, Texts.TEXTURES, Texts.SPACE);
            });
        }
    }

    private String missingSummary(Spec.Distribution d) {
        List<String> names = new ArrayList<>();
        for (Spec.Part p : d.parts) {
            if (!Install.mount(this, d, p).isEmpty()) continue;
            List<String> missing = missing(d, p);
            if (missing.isEmpty()) continue;
            String list = missing.size() > 3 ? String.join(", ", missing.subList(0, 3)) + "…" : String.join(", ", missing);
            names.add(d.parts.size() > 1 ? Texts.of(this, p.title) + " (" + list + ")" : list);
        }
        return String.join("; ", names);
    }

    private void play(Spec.Distribution d) {
        if (!idle()) return;
        if (gpu == null && needsGpu(d)) {
            note(Texts.PLAY, Texts.t(this, Texts.R_CHECKING), false);
            return;
        }
        if (selected != d) {
            note(Texts.PLAY, null, false);
            selected = d;
            textureScan = null;
            refresh(Texts.PLAY, Texts.GAME_FILES, Texts.RENDERER, Texts.OPTIONS, Texts.TEXTURES, Texts.SPACE);
        }
        if (needsAllFiles() && !Storage.allFiles(this)) { Storage.requestAllFiles(this, ASK_PERMISSION); return; }
        if (spec.localNetwork && unasked(Storage.LOCAL_NETWORK, "asked.lan")) { explainLan(d); return; }
        if (Probe.running(this) && probeDecides(d)) {
            /* A few seconds at most: the driver check decides whether the chosen DXVK mode runs. */
            setBusy(Texts.PLAY, Texts.t(this, Texts.R_CHECKING));
            handler.postDelayed(() -> { if (!isFinishing()) { setBusy(null); play(d); } }, PROBE_POLL_MS);
            return;
        }
        try {
            Launch.start(this, d, effectiveRenderer(d), hooks);
            finish();
        } catch (ActivityNotFoundException e) {
            note(Texts.PLAY, Texts.t(this, Texts.NOT_IN_BUILD), true);
        }
    }

    /** Whether the renderer this start would use waits for the driver check. */
    private boolean probeDecides(Spec.Distribution d) {
        Spec.Mode mode = spec.mode(Renderers.chosen(this, spec, d, hooks));
        return mode != null && mode.vulkanKind() && d.renderers.contains(mode.id);
    }

    /** Before the system's "Nearby devices" request on Android 17: what the local network is for.
     *  Asked once; "Not now" and the system's answer both go on to the game. */
    private void explainLan(Spec.Distribution d) {
        ui.show(ui.dialog().setTitle(Texts.t(this, Texts.LAN_TITLE)).setMessage(Texts.t(this, Texts.LAN_WHY))
            .setPositiveButton(Texts.t(this, Texts.CONTINUE), (dlg, w) -> {
                State.put(this, State.CHOICES, "asked.lan", "1");
                pendingPlay = d;
                requestPermissions(new String[] {Storage.LOCAL_NETWORK}, ASK_PERMISSION);
            })
            .setNegativeButton(Texts.t(this, Texts.NOT_NOW), (dlg, w) -> {
                State.put(this, State.CHOICES, "asked.lan", "1");
                play(d);
            }));
    }

    /* -------------------------------------------------------- game files */

    private boolean allFixed() {
        for (Spec.Part p : selected.parts) if (!p.fixed) return false;
        return true;
    }

    private void refreshFiles(boolean idle) {
        files.removeAllViews();
        LinearLayout card = section(files, Texts.GAME_FILES);
        if (initializing) return;
        for (Spec.Part p : selected.parts) {
            File folder = Install.folder(this, spec, selected, p);
            String mount = Install.mount(this, selected, p);
            List<String> missing = mount.isEmpty() ? missing(selected, p) : new ArrayList<>();
            if (selected.parts.size() > 1) card.addView(ui.label(Texts.of(this, p.title), 15, ui.text));
            /* The folder once; a fixed part says so without repeating it. */
            card.addView(ui.label(mount.isEmpty() ? folder.getPath() : Uri.decode(mount), 12, ui.muted));
            if (!missing.isEmpty()) {
                String list = missing.size() > 4 ? String.join(", ", missing.subList(0, 4)) + "…" : String.join(", ", missing);
                card.addView(ui.label(folder.isDirectory() ? Texts.fmt(this, Texts.MISSING, list) : Texts.t(this, Texts.NOT_FOUND_YET), 12, ui.error));
            }
            if (p.fixed && mount.isEmpty()) card.addView(ui.label(Texts.t(this, Texts.FIXED_HINT), 12, ui.muted));
        }
        String hint = Texts.of(this, spec.gameFilesHint);
        if (!hint.isEmpty()) card.addView(ui.label(hint, 13, ui.muted));
        boolean fixed = allFixed();
        TextView folder = ui.button(Texts.t(this, fixed ? Texts.IMPORT_FOLDER : Texts.FOLDER), Ui.SECONDARY,
            () -> pick(Pickers.FOLDER, ASK_FOLDER, spec.storageRoot()));
        TextView archive = ui.button(Texts.t(this, fixed ? Texts.IMPORT_ARCHIVE : Texts.ARCHIVE), Ui.SECONDARY,
            () -> pick(Pickers.ZIP, ASK_ZIP, null));
        card.addView(ui.buttons(folder, archive));
        Ui.enable(folder, idle);
        Ui.enable(archive, idle);
        int picker = Pickers.state(this);
        if (picker != Pickers.OK) {
            card.addView(ui.label(Texts.t(this, picker == Pickers.DISABLED ? Texts.PICKER_DISABLED_BUILTIN : Texts.PICKER_MISSING_BUILTIN),
                12, ui.muted));
            String name = Pickers.disabledPackage();
            if (picker == Pickers.DISABLED && name != null)
                card.addView(ui.buttons(ui.button(Texts.t(this, Texts.ENABLE), Ui.QUIET, () -> Pickers.openSettings(this, name))));
        }
    }

    private void pick(int kind, int request, File near) {
        if (spec.allFilesAccess && !Storage.allFiles(this) && (kind == Pickers.FOLDER || Pickers.preferBuiltIn(this))) {
            Storage.requestAllFiles(this, ASK_PERMISSION);
            return;
        }
        if (!Pickers.pick(this, kind, request, near, false))
            note(request == ASK_DRIVER ? Texts.RENDERER : Texts.GAME_FILES, Texts.fmt(this, Texts.E_PICKER, "—"), true);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Uri uri = result == RESULT_OK && data != null ? data.getData() : null;
        String path = result == RESULT_OK && data != null ? data.getStringExtra(FileBrowserActivity.RESULT) : null;
        if (uri == null && path == null) {
            /* A picker that closed by itself: offer the built-in browser at once. */
            if (Pickers.instantCancel() && (request == ASK_FOLDER || request == ASK_ZIP || request == ASK_DRIVER))
                Pickers.pick(this, request == ASK_FOLDER ? Pickers.FOLDER : Pickers.ZIP, request, null, true);
            if (request == ASK_TARGET) dropPending();
            return;
        }
        Pickers.resetInstantCancels();
        if (request == ASK_FOLDER) chooseFolder(path != null ? new File(path) : Storage.treePath(uri));
        else if (request == ASK_ZIP) readArchive(uri, path != null ? new File(path) : null);
        else if (request == ASK_TARGET) unpackInto(path != null ? new File(path) : Storage.treePath(uri));
        else if (request == ASK_DRIVER) importDriver(uri, path != null ? new File(path) : null);
    }

    private void chooseFolder(File dir) {
        if (dir == null || !dir.isDirectory()) { error(Texts.t(this, Texts.E_NO_PATH)); return; }
        setBusy(Texts.t(this, Texts.SEARCHING));
        background(() -> Install.discover(spec, dir), found -> {
            setBusy(null);
            if (found.isEmpty()) { error(Texts.t(this, Texts.NOTHING_FOUND)); return; }
            List<File> sources = new ArrayList<>(), targets = new ArrayList<>();
            List<List<Glob>> needed = new ArrayList<>();
            StringBuilder body = new StringBuilder();
            for (Install.Found f : found) {
                if (!f.part.fixed) { Install.choose(this, f.distribution, f.part, f.folder); continue; }
                File target = Install.folder(this, spec, f.distribution, f.part);
                if (sameFile(f.folder, target)) continue;
                sources.add(f.folder);
                targets.add(target);
                needed.add(f.part.needed);
                body.append(Texts.of(this, f.part.title)).append(": ").append(f.folder.getPath()).append(" → ").append(target.getPath()).append('\n');
            }
            refresh();
            if (sources.isEmpty()) { note(Texts.t(this, Texts.READY), false); return; }
            for (File t : targets) if (t.exists()) { body.append('\n').append(Texts.t(this, Texts.REPLACE)); break; }
            ui.show(ui.dialog().setTitle(Texts.t(this, Texts.IMPORT_TITLE)).setMessage(withNotificationNote(body.toString().trim()))
                .setPositiveButton(Texts.t(this, Texts.COPY), (dlg, w) -> startJob(new Install.CopyJob(this, sources, targets, needed)))
                .setNeutralButton(Texts.t(this, Texts.MOVE), (dlg, w) -> startJob(new Install.MoveJob(this, sources, targets)))
                .setNegativeButton(Texts.t(this, Texts.CANCEL), null));
        }, e -> { setBusy(null); error(Texts.failure(this, Failure.of(e))); });
    }

    private static boolean sameFile(File a, File b) {
        try { return a.getCanonicalPath().equals(b.getCanonicalPath()); } catch (IOException e) { return a.equals(b); }
    }

    private void readArchive(Uri uri, File file) {
        dropPending();
        final ParcelFileDescriptor fd;
        try {
            fd = file != null ? ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
                : getContentResolver().openFileDescriptor(uri, "r");
            if (fd == null) throw new IOException(String.valueOf(uri));
        } catch (IOException | RuntimeException e) {
            error(Texts.fmt(this, Texts.E_IO, e.getMessage()));
            return;
        }
        if (!Storage.seekable(fd)) {
            try { fd.close(); } catch (IOException ignored) { /* nothing to keep */ }
            error(Texts.t(this, Texts.E_REMOTE));
            return;
        }
        File path = file != null ? file : Storage.fileOf(uri, fd);
        setBusy(Texts.t(this, Texts.READING));
        background(() -> {
            Zip zip = new Zip(new ParcelFileDescriptor.AutoCloseInputStream(fd).getChannel());
            try {
                List<Install.ArchivePart> plan = Install.plan(zip, spec);
                if (plan.isEmpty()) throw new Failure(Failure.NOT_FOUND, null);
                return new Object[] {zip, plan};
            } catch (IOException | RuntimeException e) {
                zip.close();
                throw e;
            }
        }, read -> {
            setBusy(null);
            pendingZip = (Zip) read[0];
            @SuppressWarnings("unchecked") List<Install.ArchivePart> plan = (List<Install.ArchivePart>) read[1];
            pendingPlan = plan;
            pendingUri = uri;
            pendingFile = path;
            askImport();
        }, e -> {
            setBusy(null);
            try { fd.close(); } catch (IOException ignored) { /* closed with the archive */ }
            error(Texts.failure(this, Failure.of(e)));
        });
    }

    /** What an archive's part is called in the import dialog: the part, or with several
     *  distributions the distributions it is unpacked for. */
    private String importTitle(Install.ArchivePart plan) {
        List<String> names = new ArrayList<>();
        for (Install.ArchivePart p : plan.served()) {
            String name = Texts.of(this, p.part.title);
            if (spec.distributions.size() > 1) {
                String title = Texts.of(this, p.distribution.title);
                name = p.distribution.parts.size() > 1 ? title + " — " + name : title;
            }
            if (!names.contains(name)) names.add(name);
        }
        return String.join(" / ", names);
    }

    private void askImport() {
        StringBuilder body = new StringBuilder();
        long size = 0;
        boolean replace = false;
        boolean mountable = pendingPlan.size() == 1 && pendingPlan.get(0).part.mount && pendingPlan.get(0).also.isEmpty();
        List<File> targets = defaultTargets();
        for (int i = 0; i < pendingPlan.size(); ++i) {
            Install.ArchivePart part = pendingPlan.get(i);
            File target = targets.get(i);
            size += part.size;
            replace |= target.exists() && target.list() != null && target.list().length > 0;
            body.append(importTitle(part)).append(": ").append(Texts.size(this, part.size))
                .append(" → ").append(target.getPath()).append('\n');
            if (part.compressed > (Math.max(1, spec.json.optJSONObject("app").optLong("mountSidecarLimitMB", 256)) << 20)) mountable = false;
        }
        File first = targets.get(0);
        body.append(Texts.fmt(this, Texts.FREE, Texts.size(this, Storage.free(first))));
        if (replace) body.append("\n\n").append(Texts.t(this, Texts.REPLACE));
        if (mountable) body.append("\n\n").append(Texts.fmt(this, Texts.ARCHIVE_STORED, Texts.size(this, pendingPlan.get(0).compressed)));
        android.app.AlertDialog.Builder b = ui.dialog().setTitle(Texts.t(this, Texts.IMPORT_TITLE)).setMessage(withNotificationNote(body.toString()))
            .setNegativeButton(Texts.t(this, Texts.CANCEL), (dlg, w) -> dropPending())
            .setOnCancelListener(dlg -> dropPending());
        b.setPositiveButton(Texts.t(this, Texts.UNPACK), (dlg, w) -> unpackDefault());
        if (mountable) b.setNeutralButton(Texts.t(this, Texts.PLAY_FROM_ARCHIVE), (dlg, w) -> mount());
        else if (!allFixed()) b.setNeutralButton(Texts.t(this, Texts.CHOOSE_PART), (dlg, w) -> pick(Pickers.FOLDER, ASK_TARGET, spec.storageRoot()));
        ui.show(b);
    }

    private File defaultTarget(Install.ArchivePart part) {
        File folder = spec.resolve(this, part.part.folder);
        if (part.part.fixed) return folder;
        return Install.present(part.part, folder) || !folder.exists() ? folder : Install.target(folder.getParentFile(), folder.getName());
    }

    /** Each part's default folder, no two parts of the import in the same one. */
    private List<File> defaultTargets() {
        List<File> targets = new ArrayList<>();
        for (Install.ArchivePart part : pendingPlan) targets.add(defaultTarget(part));
        return Install.distinct(pendingPlan, targets);
    }

    private void unpackDefault() {
        unpack(defaultTargets());
    }

    /** The player picked where non-fixed parts go. */
    private void unpackInto(File chosen) {
        if (pendingPlan == null) return;
        if (chosen == null || !chosen.isDirectory()) { error(Texts.t(this, Texts.E_NO_PATH)); dropPending(); return; }
        List<File> targets = new ArrayList<>();
        for (Install.ArchivePart part : pendingPlan)
            targets.add(part.part.fixed ? defaultTarget(part) : Install.target(chosen, spec.storage.isEmpty() ? part.part.id : spec.storage));
        unpack(Install.distinct(pendingPlan, targets));
    }

    private void unpack(List<File> targets) {
        Zip zip = pendingZip;
        List<Install.ArchivePart> plan = pendingPlan;
        pendingZip = null;   /* the job owns the archive now */
        pendingPlan = null;
        Install.UnpackJob job = new Install.UnpackJob(this, zip, plan, targets);
        State.update(this, State.CHOICES, values -> {
            values.setProperty("importing", String.join("\n", paths(targets)));
            if (pendingUri != null) values.setProperty("importingFrom", pendingUri.toString());
            else values.remove("importingFrom");
            if (pendingFile != null) values.setProperty("importingFile", pendingFile.getAbsolutePath());
            else values.remove("importingFile");
        });
        startJob(job);
    }

    private static List<String> paths(List<File> files) {
        List<String> result = new ArrayList<>();
        for (File f : files) result.add(f.getAbsolutePath());
        return result;
    }

    /** Plays the single part straight from its stored archive. */
    private void mount() {
        Install.ArchivePart part = pendingPlan.get(0);
        Zip zip = pendingZip;
        Uri uri = pendingUri;
        File file = pendingFile;
        pendingZip = null;
        pendingPlan = null;
        if (uri != null && file == null) {
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                closeQuietly(zip);
                error(Texts.t(this, Texts.E_REMOTE));
                return;
            }
        }
        String source = file != null ? file.getAbsolutePath() : uri.toString();
        File index = new File(State.folder(this), "mount-" + part.distribution.id + "-" + part.part.id + ".zmi");
        File sidecar = new File(State.folder(this), "mount-" + part.distribution.id + "-" + part.part.id);
        startJob(new MountJob(zip, part, index, sidecar, () -> State.update(this, State.CHOICES, values -> {
            values.setProperty(Install.key(part.distribution, part.part), sidecar.getAbsolutePath());
            values.setProperty(Install.key(part.distribution, part.part) + ".mount", source);
        })));
    }

    /** Unpacks a stored archive's few compressed files beside it and writes the game's index. */
    private final class MountJob extends Work.Job {
        final Zip zip;
        final Install.ArchivePart part;
        final File index, sidecar;
        final Runnable record;

        MountJob(Zip zip, Install.ArchivePart part, File index, File sidecar, Runnable record) {
            super(Texts.t(LauncherActivity.this, Texts.JOB_INDEX), sidecar);
            this.zip = zip;
            this.part = part;
            this.index = index;
            this.sidecar = sidecar;
            this.record = record;
            total = part.compressed;
        }

        @Override void work() throws IOException {
            try {
                StoredArchive.Plan plan = StoredArchive.plan(zip, part.root, part.part.needed);
                if (sidecar.exists()) Install.delete(sidecar);
                byte[] buffer = new byte[1 << 20];
                for (StoredArchive.Item item : plan.items) {
                    if (item.stored()) continue;
                    file = item.path;
                    File out = new File(sidecar, item.path);
                    if (!out.getParentFile().isDirectory() && !out.getParentFile().mkdirs()) throw new Failure(Failure.READ_ONLY, out.getParent());
                    java.util.zip.CRC32 crc = new java.util.zip.CRC32();
                    try (java.io.InputStream in = zip.open(item.entry); java.io.OutputStream o = new java.io.FileOutputStream(out)) {
                        for (int n; (n = in.read(buffer)) > 0;) {
                            check();
                            o.write(buffer, 0, n);
                            crc.update(buffer, 0, n);
                            done += n;
                        }
                    }
                    if (crc.getValue() != item.entry.crc) throw new Failure(Failure.CORRUPT, item.path);
                }
                StoredArchive.writeIndex(plan, zip.length(), StoredArchive.fingerprint(zip), index);
                record.run();
            } finally {
                closeQuietly(zip);
            }
        }
    }

    private static void closeQuietly(Zip zip) {
        if (zip == null) return;
        try { zip.close(); } catch (IOException ignored) { /* only read */ }
    }

    private void dropPending() {
        closeQuietly(pendingZip);
        pendingZip = null;
        pendingPlan = null;
        pendingUri = null;
        pendingFile = null;
    }

    /** Imports that ended with the process leave nothing half-done behind. */
    private boolean recover() {
        String importing = State.get(this, State.CHOICES, "importing", "");
        boolean found = false;
        for (String path : importing.split("\n")) if (!path.isEmpty()) found |= Install.recover(new File(path));
        for (Spec.Distribution d : spec.distributions)
            for (Spec.Part p : d.parts) if (p.fixed && Storage.allFiles(this)) found |= Install.recover(Install.folder(this, spec, d, p));
        if (!importing.isEmpty()) State.put(this, State.CHOICES, "importing", null);
        return found;
    }

    /* ------------------------------------------------------------ work */

    /** Starts long work. The notification permission is asked first, once, from the confirmation
     *  that explained it: the system's dialog then neither covers the progress nor outlives a short
     *  job. The work starts after the answer, whatever it is. */
    private void startJob(Work.Job job) {
        if (notificationsUnasked()) {
            State.put(this, State.CHOICES, "asked.notifications", "1");
            pendingJob = job;
            requestPermissions(new String[] {Storage.NOTIFICATIONS}, ASK_PERMISSION);
            return;
        }
        runJob(job);
    }

    /** Work without a confirmation of its own explains the notification request first. */
    private void confirmJob(Work.Job job) {
        if (!notificationsUnasked()) { startJob(job); return; }
        ui.show(ui.dialog().setTitle(Texts.t(this, Texts.NOTIFY_TITLE)).setMessage(Texts.t(this, Texts.PERM_NOTIFY))
            .setPositiveButton(Texts.t(this, Texts.CONTINUE), (dlg, w) -> startJob(job))
            .setNegativeButton(Texts.t(this, Texts.CANCEL), null));
    }

    private void runJob(Work.Job job) {
        if (!Work.start(this, job)) return;
        ++textureEpoch;
        textureScanning = false;
        textureScan = null;
        note(job.section, null, false);
        handler.removeCallbacks(watcher);
        handler.post(watcher);
        refresh(Texts.PLAY, Texts.GAME_FILES, Texts.TEXTURES, Texts.SPACE);
    }

    private final Runnable watcher = new Runnable() {
        @Override public void run() {
            Work.Job job = Work.current;
            if (job == null) { work.setVisibility(View.GONE); return; }
            work.setVisibility(job.finished ? View.GONE : View.VISIBLE);
            if (!job.finished) {
                workTitle.setText(job.title.toUpperCase(java.util.Locale.getDefault()));
                workBar.setIndeterminate(job.total <= 0);
                workBar.setProgress(job.permille());
                String line = job.progressText(LauncherActivity.this);
                workText.setText(job.file.isEmpty() ? line : line + " · " + job.file);
                Ui.enable(workStop, !job.cancelled);
                handler.postDelayed(this, 250);
            } else if (visible) {
                finished(job);
            }
        }
    };

    private void finished(Work.Job job) {
        Work.current = null;
        String from = State.get(this, State.CHOICES, "importingFrom", ""), fromFile = State.get(this, State.CHOICES, "importingFile", "");
        State.update(this, State.CHOICES, values -> {
            values.remove("importing");
            values.remove("importingFrom");
            values.remove("importingFile");
        });
        if (job.failure != null) {
            note(job.section, job.failure.code == Failure.CANCELLED ? Texts.t(this, Texts.E_CANCELLED)
                : Texts.failure(this, job.failure), job.failure.code != Failure.CANCELLED);
        } else {
            if (job instanceof Install.UnpackJob) {
                Install.UnpackJob unpack = (Install.UnpackJob) job;
                for (int i = 0; i < unpack.plans.size(); ++i)
                    for (Install.ArchivePart served : unpack.plans.get(i).served())
                        if (!served.part.fixed) Install.choose(this, served.distribution, served.part, unpack.targets.get(i));
                note(job.section, Texts.t(this, Texts.DONE), false);
                askDeleteArchive(unpack.targets.get(0), from, fromFile);
            } else if (job instanceof Cleanup.Job) {
                note(job.section, Texts.fmt(this, Texts.CLEAN_DONE, Texts.size(this, job.done)), false);
            } else {
                note(job.section, Texts.t(this, Texts.DONE), false);
            }
        }
        textureScan = null;
        refresh(Texts.PERM_FILES, Texts.PLAY, Texts.GAME_FILES, Texts.RENDERER, Texts.TEXTURES, Texts.SPACE);
    }

    private void askStop() {
        Work.Job job = Work.current;
        if (job == null || job.finished) return;
        ui.show(ui.dialog().setMessage(Texts.t(this, Texts.STOP_ASK))
            .setPositiveButton(Texts.t(this, Texts.STOP), (d, w) -> {
                job.cancelled = true;
                if (textures != null && job.section == Texts.TEXTURES) textures.cancel();
            })
            .setNegativeButton(Texts.t(this, Texts.CONTINUE), null));
    }

    private void askDeleteArchive(File target, String uri, String file) {
        if (uri.isEmpty() && file.isEmpty()) return;
        String name = !file.isEmpty() ? new File(file).getName() : Uri.decode(Uri.parse(uri).getLastPathSegment());
        long size = !file.isEmpty() ? new File(file).length() : -1;
        ui.show(ui.dialog().setMessage(Texts.fmt(this, Texts.DELETE_ARCHIVE, target.getPath(), name, size >= 0 ? Texts.size(this, size) : "?"))
            .setPositiveButton(Texts.t(this, Texts.DELETE), (d, w) -> {
                boolean deleted = false;
                if (!uri.isEmpty()) {
                    try { deleted = DocumentsContract.deleteDocument(getContentResolver(), Uri.parse(uri)); }
                    catch (Exception e) { android.util.Log.i("Launcher", "archive document: " + e); }
                }
                if (!deleted && !file.isEmpty()) new File(file).delete();
            })
            .setNegativeButton(Texts.t(this, Texts.KEEP), null));
    }

    /* --------------------------------------------------------- renderer */

    private boolean convertedTextures() {
        return textureScan != null && textureScan.converted != 0 && textureSourceKey().equals(textureSource);
    }

    private void refreshRenderer() {
        renderer.removeAllViews();
        if (selected.renderers.size() < 2 || gpu == null) return;
        LinearLayout card = section(renderer, Texts.RENDERER);
        List<Renderers.Status> statuses = Renderers.evaluate(this, spec, selected, gpu, convertedTextures());
        String explicit = Renderers.explicitChoice(this, spec, selected, hooks);
        String chosen = explicit != null ? explicit : spec.defaultMode;
        for (Renderers.Status s : statuses) {
            String description = Texts.of(this, s.mode.description);
            /* A mode the driver check has not confirmed says so, and is never picked by itself. */
            String hint = !s.available ? Texts.t(this, Texts.UNAVAILABLE) + ": " + s.reason
                : s.verified ? description : (description.isEmpty() ? "" : description + "\n") + s.reason;
            /* The port's default mode is its recommendation, marked while it can run here. */
            String title = s.available && s.mode.id.equals(spec.defaultMode)
                ? s.mode.title + " · " + Texts.t(this, Texts.RECOMMENDED) : s.mode.title;
            card.addView(ui.choice(title, hint, s.mode.id.equals(chosen), s.available, !s.available ? null : () -> {
                Renderers.choose(this, selected, hooks, s.mode.id);
                refresh(Texts.RENDERER, Texts.TEXTURES, Texts.PLAY);
            }));
        }
        String effective = Renderers.effective(spec.defaultMode, statuses, chosen, explicit != null);
        Renderers.Status current = Renderers.status(statuses, chosen);
        Spec.Mode used = spec.mode(effective), fallback = spec.mode(spec.defaultMode);
        if (!effective.equals(chosen) && current != null) {
            card.addView(ui.label(Texts.fmt(this, Texts.N_FALLBACK, current.mode.title, current.reason, used != null ? used.title : effective), 13, ui.error));
        } else if (current != null && !current.verified && fallback != null && !fallback.id.equals(chosen)) {
            card.addView(ui.label(Texts.fmt(this, Texts.N_UNCHECKED, current.mode.title, fallback.title), 13, ui.error));
        }
        Spec.Mode turnip = Probe.turnipMode(spec);
        if (turnip != null && selected.renderers.contains(turnip.id) && gpu.qualcomm()) {
            File own = TurnipDriver.chosen(this);
            /* The driver is a setting of its own under the modes, set apart like the options. */
            LinearLayout block = ui.setting(card, false);
            block.addView(ui.settingTitle(Texts.fmt(this, Texts.TURNIP_DRIVER, own != null ? TurnipDriver.title(this)
                : Texts.t(this, Texts.TURNIP_BUILTIN))));
            block.addView(ui.label(Texts.t(this, Texts.TURNIP_HINT), 12, ui.muted));
            TextView choose = ui.button(Texts.t(this, Texts.TURNIP_CHOOSE), Ui.SECONDARY, () -> pick(Pickers.ZIP, ASK_DRIVER, null));
            if (own == null) block.addView(ui.buttons(choose));
            else block.addView(ui.buttons(choose, ui.button(Texts.t(this, Texts.TURNIP_RESET), Ui.SECONDARY, this::resetDriver)));
        }
        /* A footnote about the device, apart from the controls above it. */
        TextView device = ui.label(Texts.fmt(this, Texts.GPU, gpu.renderer.isEmpty() ? "?" : gpu.renderer, Gpu.version(gpu.vulkan))
            + "\n" + Texts.t(this, Texts.N_APPLIES), 12, ui.muted);
        device.setPadding(0, ui.dp(14), 0, 0);
        card.addView(device);
    }

    /** The player's own Turnip driver from a picked package or library; the driver check runs for it. */
    private void importDriver(Uri uri, File file) {
        setBusy(Texts.RENDERER, Texts.t(this, Texts.TURNIP_COPYING));
        background(() -> TurnipDriver.install(this, uri, file), title -> {
            setBusy(null);
            note(Texts.RENDERER, Texts.fmt(this, Texts.TURNIP_DRIVER, title), false);
            driverChanged();
        }, problem -> {
            setBusy(null);
            note(Texts.RENDERER, Texts.fmt(this, Texts.E_TURNIP, String.valueOf(problem.getMessage())), true);
        });
    }

    private void resetDriver() {
        background(() -> { TurnipDriver.reset(this); return true; }, done -> driverChanged(), null);
    }

    private void driverChanged() {
        checkDrivers();
        refresh(Texts.RENDERER, Texts.TEXTURES, Texts.PLAY);
    }

    /* ---------------------------------------------------------- options */

    private void refreshOptions() {
        for (LinearLayout holder : optionPages) holder.removeAllViews();
        List<Spec.Option> list = spec.options(selected.id);
        LinearLayout[] cards = new LinearLayout[PAGES.length];
        boolean[] first = new boolean[PAGES.length];
        java.util.Arrays.fill(first, true);
        if (selected.intro) {
            cards[0] = section(optionPages[0], Texts.OPTIONS);
            String key = "intro." + selected.id;
            ui.setting(cards[0], true).addView(ui.toggle(Texts.t(this, Texts.SKIP_INTRO), null,
                "1".equals(State.get(this, State.CHOICES, key, selected.introDefault ? "1" : "0")),
                on -> State.put(this, State.CHOICES, key, on ? "1" : "0")));
            first[0] = false;
        }
        for (Spec.Option o : list) {
            if (o.arm64Only && !android.os.Process.is64Bit()) continue;
            int at = java.util.Arrays.asList(PAGES).indexOf(o.page);
            if (at < 0 || at == PAGES.length - 1) at = 0;
            if (cards[at] == null) cards[at] = section(optionPages[at], Texts.OPTIONS);
            LinearLayout card = cards[at];
            String key = "option." + o.key, value = Launch.option(this, o);
            LinearLayout block = ui.setting(card, first[at]);
            first[at] = false;
            if ("bool".equals(o.type)) {
                block.addView(ui.toggle(Texts.of(this, o.title), Texts.of(this, o.hint), "1".equals(value) || "true".equals(value),
                    on -> State.put(this, State.CHOICES, key, on ? "1" : "0")));
            } else if ("range".equals(o.type)) {
                int current;
                try { current = Integer.parseInt(value.trim()); } catch (NumberFormatException e) { current = o.min; }
                block.addView(ui.slider(Texts.of(this, o.title), Texts.of(this, o.hint), o.min, o.max, o.step,
                    Math.max(o.min, Math.min(o.max, current)), o.unit, v -> State.put(this, State.CHOICES, key, Integer.toString(v))));
            } else if ("choice".equals(o.type)) {
                block.addView(ui.settingTitle(Texts.of(this, o.title)));
                String hint = Texts.of(this, o.hint);
                if (!hint.isEmpty()) block.addView(ui.label(hint, 12, ui.muted));
                if (o.choices.size() > DROPDOWN_FROM) {
                    /* A long list folds into one field that opens it as a dialog. */
                    int current = Math.max(0, o.choices.indexOf(value));
                    block.addView(ui.choice(Texts.of(this, o.choiceTitles.get(current)) + "  ▾", null, true, true,
                        () -> chooseOption(o, key, current)));
                    continue;
                }
                for (int i = 0; i < o.choices.size(); ++i) {
                    String choice = o.choices.get(i);
                    block.addView(ui.choice(Texts.of(this, o.choiceTitles.get(i)), null, choice.equals(value), true, () -> {
                        State.put(this, State.CHOICES, key, choice);
                        refresh(Texts.OPTIONS);
                    }));
                }
            } else {
                block.addView(ui.choice(Texts.of(this, o.title), value.isEmpty() ? Texts.of(this, o.hint) : value, false, true,
                    () -> editText(o, key, value)));
            }
        }
        /* The diagnostic report goes with the crash monitor. */
        if (cards[PAGE_DIAGNOSTICS] == null) cards[PAGE_DIAGNOSTICS] = section(optionPages[PAGE_DIAGNOSTICS], Texts.OPTIONS);
        cards[PAGE_DIAGNOSTICS].addView(ui.buttons(ui.button(Texts.t(this, Texts.COPY_DIAGNOSTICS), Ui.SECONDARY, this::copyDiagnostics)));
        String hint = Texts.of(this, spec.optionsHint);
        if (!hint.isEmpty()) {
            for (LinearLayout card : cards) {
                if (card == null) continue;
                TextView note = ui.label(hint, 13, ui.muted);
                note.setPadding(0, ui.dp(14), 0, 0);
                card.addView(note);
                break;
            }
        }
    }

    /** Choice options with more choices than this show one field with a list dialog instead of a row each. */
    static final int DROPDOWN_FROM = 3;

    private void chooseOption(Spec.Option o, String key, int current) {
        String[] titles = new String[o.choices.size()];
        for (int i = 0; i < titles.length; ++i) titles[i] = Texts.of(this, o.choiceTitles.get(i));
        ui.show(ui.dialog().setTitle(Texts.of(this, o.title)).setSingleChoiceItems(titles, current, (d, which) -> {
            State.put(this, State.CHOICES, key, o.choices.get(which));
            d.dismiss();
            refresh(Texts.OPTIONS);
        }).setNegativeButton(Texts.t(this, Texts.CANCEL), null));
    }

    private void editText(Spec.Option o, String key, String value) {
        EditText field = new EditText(this);
        field.setText(value);
        field.setSingleLine(false);
        field.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        ui.show(ui.dialog().setTitle(Texts.of(this, o.title)).setMessage(Texts.of(this, o.hint)).setView(field)
            .setPositiveButton(Texts.t(this, Texts.OK), (d, w) -> {
                State.put(this, State.CHOICES, key, field.getText().toString().trim());
                refresh(Texts.OPTIONS);
            })
            .setNegativeButton(Texts.t(this, Texts.CANCEL), null));
    }

    /* --------------------------------------------------------- textures */

    private File textureRoot() {
        Spec.Part first = selected.parts.get(0);
        return Install.folder(this, spec, selected, first);
    }

    private String textureSourceKey() {
        return selected.id + "\n" + textureRoot().getAbsolutePath() + "\n"
            + Install.mount(this, selected, selected.parts.get(0));
    }

    private void textureScanFinished(String source, long epoch, TextureBackend.Scan scan) {
        if (epoch != textureEpoch) return;
        textureScanning = false;
        if (source.equals(textureSource)) textureScan = scan;
        refresh(Texts.TEXTURES, Texts.RENDERER);
    }

    private interface TextureOperation<T> { T run(File index, int archiveFd); }

    private <T> T withTextureArchive(Spec.Distribution distribution, TextureOperation<T> operation) throws IOException {
        Spec.Part part = distribution.parts.get(0);
        String mount = Install.mount(this, distribution, part);
        if (mount.isEmpty()) return operation.run(null, -1);
        File index = new File(State.folder(this), "mount-" + distribution.id + "-" + part.id + ".zmi");
        try (ParcelFileDescriptor fd = mount.startsWith("content:")
                ? getContentResolver().openFileDescriptor(Uri.parse(mount), "r")
                : ParcelFileDescriptor.open(new File(mount), ParcelFileDescriptor.MODE_READ_ONLY)) {
            if (fd == null) throw new IOException("Cannot open game archive");
            return operation.run(index, fd.getFd());
        }
    }

    private void refreshTextures(boolean idle) {
        texturesBox.removeAllViews();
        if (spec.textureBackend.isEmpty() || gpu == null) return;
        LinearLayout card = section(texturesBox, Texts.TEXTURES);
        if (initializing) return;
        if (!Install.ready(this, spec, selected)) return;
        if (textures == null) {
            try {
                textures = (TextureBackend) Class.forName(spec.textureBackend).getDeclaredConstructor().newInstance();
            } catch (ReflectiveOperationException | ClassCastException | LinkageError e) {
                android.util.Log.w("Launcher", "textures: " + e);
                return;
            }
        }
        String source = textureSourceKey();
        if (!source.equals(textureSource)) {
            textureSource = source;
            textureScan = null;
            note(Texts.TEXTURES, null, false);
        }
        if (textureScan == null) {
            if (!textureScanning && idle) {
                File root = textureRoot();
                TextureBackend backend = textures;
                long epoch = textureEpoch;
                textureScanning = true;
                background(() -> backend.scan(root), scan -> textureScanFinished(source, epoch, scan), failure -> {
                    TextureBackend.Scan scan = new TextureBackend.Scan();
                    scan.failure = failure.getMessage() != null ? failure.getMessage() : failure.toString();
                    textureScanFinished(source, epoch, scan);
                });
            }
            return;
        }
        TextureBackend.Scan s = textureScan;
        boolean converted = s.converted != 0;
        if (s.failure != null) {
            note(Texts.TEXTURES, s.failure, true);
            return;
        }
        if (converted) {
            card.addView(ui.label(Texts.fmt(this, Texts.TEX_DONE, s.converted == TextureBackend.ASTC ? "ASTC" : "ETC2",
                Texts.size(this, s.convertedBytes)), 14, ui.text));
            if (s.originalsRemoved) card.addView(ui.label(Texts.t(this, Texts.TEX_GONE), 13, ui.muted));
            List<TextView> buttons = new ArrayList<>();
            if (s.removable > 0) buttons.add(ui.button(Texts.fmt(this, Texts.TEX_REMOVE, Texts.size(this, s.removable)), Ui.SECONDARY,
                () -> ui.show(ui.dialog().setTitle(Texts.t(this, Texts.TEXTURES))
                    .setMessage(Texts.fmt(this, Texts.TEX_REMOVE_ASK, Texts.size(this, s.removable)))
                    .setPositiveButton(Texts.t(this, Texts.DELETE), (d, w) -> startTextures(TEX_REMOVE_ORIGINALS))
                    .setNegativeButton(Texts.t(this, Texts.CANCEL), null))));
            if (!s.originalsRemoved) buttons.add(ui.button(Texts.t(this, Texts.TEX_UNDO), Ui.SECONDARY, () -> startTextures(0)));
            for (TextView b : buttons) Ui.enable(b, idle);
            if (!buttons.isEmpty()) card.addView(ui.buttons(buttons.toArray(new TextView[0])));
            return;
        }
        if (Boolean.TRUE.equals(dxtSupport())) return;
        if (s.textures == 0) { card.addView(ui.label(Texts.t(this, Texts.TEX_NOTHING), 13, ui.muted)); return; }
        card.addView(ui.label(Texts.t(this, Texts.TEX_WHY), 13, ui.muted));
        card.addView(ui.label(Texts.fmt(this, s.estimated ? Texts.TEX_ESTIMATE : Texts.TEX_FOUND,
            s.textures, Texts.size(this, s.bytes)), 14, ui.text));
        List<TextView> buttons = new ArrayList<>();
        if (gpu.astc) buttons.add(ui.button(Texts.fmt(this, Texts.TEX_CONVERT, "ASTC"), Ui.SECONDARY, () -> startTextures(TextureBackend.ASTC)));
        buttons.add(ui.button(Texts.fmt(this, Texts.TEX_CONVERT, "ETC2"), Ui.SECONDARY, () -> startTextures(TextureBackend.ETC2)));
        for (TextView b : buttons) Ui.enable(b, idle);
        card.addView(ui.buttons(buttons.toArray(new TextView[0])));
    }

    /** format 0 removes the conversion, TEX_REMOVE_ORIGINALS the originals it replaced. */
    private void startTextures(int format) {
        File root = textureRoot();
        Spec.Distribution distribution = selected;
        TextureBackend backend = textures;
        confirmJob(new Work.Job(Texts.TEXTURES, Texts.t(this, Texts.JOB_TEXTURES), root) {
            @Override void work() throws Exception {
                Thread poll = new Thread(() -> {
                    while (!finished) {
                        long[] p = backend.progress();
                        if (p != null && p.length >= 4) { done = p[2]; total = p[3]; itemsDone = p[0]; itemsTotal = p[1]; }
                        try { Thread.sleep(250); } catch (InterruptedException e) { return; }
                    }
                }, "texture-progress");
                poll.start();
                int result = format == 0 ? backend.undo(root) : format == TEX_REMOVE_ORIGINALS ? backend.removeOriginals(root)
                    : withTextureArchive(distribution,
                        (index, fd) -> backend.convert(root, format, Runtime.getRuntime().availableProcessors(), index, fd));
                poll.interrupt();
                check();
                if (result != 0) throw new Failure(Failure.IO, backend.message());
            }
        });
    }

    /* ------------------------------------------------------------ space */

    private void refreshSpace(boolean idle) {
        space.removeAllViews();
        if (initializing) return;
        boolean any = false;
        for (Spec.Category c : spec.categories) any |= c.part.isEmpty() || selected.part(c.part) != null;
        if (!any || !Install.ready(this, spec, selected)) return;
        LinearLayout card = section(space, Texts.SPACE);
        TextView clean = ui.button(Texts.t(this, Texts.CLEAN), Ui.SECONDARY, this::scanCleanup);
        card.addView(ui.buttons(clean));
        Ui.enable(clean, idle);
    }

    private void scanCleanup() {
        setBusy(Texts.SPACE, Texts.t(this, Texts.CLEAN_SCAN));
        background(() -> {
            List<Cleanup.Plan> plans = new ArrayList<>();
            for (Spec.Part p : selected.parts) {
                if (!Install.mount(this, selected, p).isEmpty()) continue;
                List<Spec.Category> categories = new ArrayList<>();
                for (Spec.Category c : spec.categories) if (c.part.isEmpty() || c.part.equals(p.id)) categories.add(c);
                if (!categories.isEmpty()) plans.add(Cleanup.scan(Install.folder(this, spec, selected, p), categories));
            }
            return plans;
        }, plans -> {
            setBusy(null);
            List<Cleanup.Entry> all = new ArrayList<>();
            long bytes = 0;
            for (Cleanup.Plan plan : plans) { all.addAll(plan.files); bytes += plan.bytes; }
            if (all.isEmpty()) { note(Texts.SPACE, Texts.t(this, Texts.CLEAN_NONE), false); return; }
            StringBuilder list = new StringBuilder(withNotificationNote(Texts.fmt(this, Texts.CLEAN_ASK, all.size(), Texts.size(this, bytes)))).append('\n');
            for (Spec.Category c : spec.categories) {
                long size = 0;
                int count = 0;
                for (Cleanup.Plan plan : plans)
                    for (Cleanup.Entry e : plan.files) {
                        String path = e.file.getAbsolutePath().substring(plan.root.getAbsolutePath().length() + 1);
                        for (Glob g : c.globs) if (g.matches(path)) { size += e.size; ++count; break; }
                    }
                if (count > 0) list.append("\n• ").append(Texts.of(this, c.title)).append(" — ").append(count).append(", ").append(Texts.size(this, size));
            }
            for (Cleanup.Plan plan : plans)
                for (Cleanup.Entry e : plan.files)
                    list.append("\n").append(e.file.getAbsolutePath().substring(plan.root.getAbsolutePath().length() + 1));
            ScrollView scroll = new ScrollView(this);
            TextView contents = ui.label(list.toString(), 13, ui.text);
            contents.setPadding(ui.dp(20), ui.dp(8), ui.dp(20), ui.dp(8));
            scroll.addView(contents);
            ui.show(ui.dialog().setTitle(Texts.t(this, Texts.CLEAN)).setView(scroll)
                .setPositiveButton(Texts.t(this, Texts.DELETE), (d, w) -> deletePlans(plans))
                .setNegativeButton(Texts.t(this, Texts.CANCEL), null));
        }, e -> { setBusy(null); note(Texts.SPACE, Texts.failure(this, Failure.of(e)), true); });
    }

    private void deletePlans(List<Cleanup.Plan> plans) {
        List<Cleanup.Entry> all = new ArrayList<>();
        for (Cleanup.Plan plan : plans) all.addAll(plan.files);
        if (plans.size() == 1) { startJob(new Cleanup.Job(this, plans.get(0))); return; }
        startJob(new Work.Job(Texts.SPACE, Texts.t(this, Texts.JOB_CLEAN), plans.get(0).root) {
            @Override void work() throws Exception {
                for (Cleanup.Plan plan : plans) { total += plan.bytes; itemsTotal += plan.files.size(); }
                for (Cleanup.Plan plan : plans) {
                    check();
                    Cleanup.Job one = new Cleanup.Job(LauncherActivity.this, plan);
                    one.work();
                    done += one.done;
                    itemsDone += one.itemsDone;
                }
            }
        });
    }

    /* ---------------------------------------------------------- updates */

    private void checkUpdates(boolean manual) {
        if (checking || !spec.updates) return;
        checking = true;
        note(Texts.ABOUT, null, false);
        refreshAbout();
        background(() -> Updates.check(this), info -> {
            checking = false;
            if (manual) note(Texts.ABOUT, Updates.available(this) == null ? Texts.t(this, Texts.UP_TO_DATE) : null, false);
            refresh(Texts.ABOUT, Texts.UPDATE_AVAILABLE);
        }, e -> {
            checking = false;
            if (manual) note(Texts.ABOUT, Texts.fmt(this, Texts.UPDATE_FAILED, e.getMessage()), true);
            refresh(Texts.ABOUT, Texts.UPDATE_AVAILABLE);
        });
    }

    private void refreshUpdate() {
        update.removeAllViews();
        Updates.Info info = spec.updates ? Updates.available(this) : null;
        if (info == null) return;
        LinearLayout card = ui.card(update);
        attach(card, notice(Texts.UPDATE_AVAILABLE));
        updateOffer(card, info, Texts.UPDATE_AVAILABLE);
    }

    /** A found update: its version, a signer warning and Download, What's new and Skip. Shown on the
     *  first page, where an automatic check's result is seen, and in About under "Check for updates",
     *  so a check started there answers there. */
    private void updateOffer(LinearLayout card, Updates.Info info, int section) {
        card.addView(ui.label(Texts.fmt(this, Texts.UPDATE_AVAILABLE, info.versionName, Updates.installedName(this)), 16, ui.accent));
        if (!Updates.sameSigner(this, info)) card.addView(ui.label(Texts.t(this, Texts.UPDATE_SIGNER), 13, ui.error));
        List<TextView> buttons = new ArrayList<>();
        if (!info.apkUrl.isEmpty()) buttons.add(ui.button(Texts.t(this, Texts.DOWNLOAD) + (info.size > 0 ? " · " + Texts.size(this, info.size) : ""),
            Ui.SECONDARY, () -> open(info.apkUrl, section)));
        if (!info.notes.isEmpty()) buttons.add(ui.button(Texts.t(this, Texts.WHATS_NEW), Ui.SECONDARY, () -> showNotes(info)));
        buttons.add(ui.button(Texts.t(this, Texts.SKIP_VERSION), Ui.QUIET, () -> { Updates.skip(this, info.versionCode); refresh(Texts.ABOUT, Texts.UPDATE_AVAILABLE); }));
        card.addView(ui.buttons(buttons.toArray(new TextView[0])));
    }

    private void showNotes(Updates.Info info) {
        ScrollView scroll = new ScrollView(this);
        TextView text = ui.label(info.notes.replace("**", "").replace("## ", ""), 14, ui.text);
        text.setPadding(ui.dp(20), ui.dp(8), ui.dp(20), ui.dp(8));
        text.setTextIsSelectable(true);
        scroll.addView(text);
        android.app.AlertDialog.Builder b = ui.dialog().setTitle(info.versionName).setView(scroll).setPositiveButton(Texts.t(this, Texts.OK), null);
        if (!info.page.isEmpty()) b.setNeutralButton(Texts.t(this, Texts.RELEASES), (d, w) -> open(info.page, Texts.UPDATE_AVAILABLE));
        ui.show(b);
    }

    private void open(String url) {
        open(url, Texts.ABOUT);
    }

    private void open(String url, int section) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)).addCategory(Intent.CATEGORY_BROWSABLE));
        } catch (ActivityNotFoundException e) {
            note(section, url, true);
        }
    }

    /* ------------------------------------------------------------ about */

    private void refreshAbout() {
        about.removeAllViews();
        LinearLayout card = section(about, Texts.ABOUT);
        TextView version = ui.label(versionLine(), 14, ui.text);
        version.setTextIsSelectable(true);
        card.addView(version);
        if (!spec.github.isEmpty()) {
            TextView link = ui.label("github.com/" + spec.github, 14, ui.accent);
            link.setOnClickListener(v -> open(spec.githubUrl("")));
            card.addView(link);
            List<TextView> buttons = new ArrayList<>();
            buttons.add(ui.button(Texts.t(this, Texts.GITHUB), Ui.SECONDARY, () -> open(spec.githubUrl(""))));
            buttons.add(ui.button(Texts.t(this, Texts.RELEASES), Ui.SECONDARY, () -> open(spec.githubUrl("/releases"))));
            card.addView(ui.buttons(buttons.toArray(new TextView[0])));
        }
        if (spec.updates) {
            TextView check = ui.button(Texts.t(this, checking ? Texts.CHECKING : Texts.CHECK_UPDATES), Ui.SECONDARY, () -> checkUpdates(true));
            Ui.enable(check, !checking);
            card.addView(ui.buttons(check));
            Updates.Info info = checking ? null : Updates.available(this);
            if (info != null) updateOffer(card, info, Texts.ABOUT);
            card.addView(ui.toggle(Texts.t(this, Texts.UPDATE_AUTO), null, Updates.automatic(this),
                on -> State.put(this, State.CHOICES, "updates.auto", on ? "1" : "0")));
        }
        if (spec.languages.size() > 1) {
            String current = State.get(this, State.CHOICES, "language", "");
            TextView language = ui.button(Texts.t(this, Texts.LANGUAGE) + ": " + (current.isEmpty() ? Texts.t(this, Texts.SYSTEM_LANGUAGE)
                : current.toUpperCase(java.util.Locale.ROOT)), Ui.SECONDARY, this::chooseLanguage);
            card.addView(ui.buttons(language));
        }
        List<Spec.License> licenses = licenses();
        if (!licenses.isEmpty()) card.addView(ui.buttons(ui.button(Texts.t(this, Texts.LICENSES), Ui.SECONDARY, () -> showLicenses(licenses))));
    }

    private void copyDiagnostics() {
        String gpuText = gpu == null ? "not checked" : gpu.renderer + " (" + gpu.vendor + ")"
            + "; GLES DXT=" + (gpu.probed ? Boolean.toString(gpu.s3tc) : "unknown") + "; Vulkan=" + Gpu.version(gpu.vulkan);
        String mode = effectiveRenderer(selected);
        boolean current = textureScan != null && textureSourceKey().equals(textureSource);
        String textureText = Diagnostics.textures(!spec.textureBackend.isEmpty(), gpu != null,
            !initializing && Install.ready(this, spec, selected), textureScanning, current ? textureScan : null);
        String report = Diagnostics.report(this, Texts.of(this, selected.title), gpuText,
            mode == null ? "not checked" : mode, textureText, lastError);
        boolean copied = Diagnostics.copy(this, report);
        note(Texts.ABOUT, Texts.t(this, copied ? Texts.DIAGNOSTICS_COPIED : Texts.E_CLIPBOARD), !copied);
    }

    private void chooseLanguage() {
        List<String> codes = new ArrayList<>();
        List<String> names = new ArrayList<>();
        codes.add("");
        names.add(Texts.t(this, Texts.SYSTEM_LANGUAGE));
        for (String code : spec.languages) {
            if (Texts.index(code) == 0 && !"en".equals(code)) continue;
            codes.add(code);
            names.add(new java.util.Locale(code).getDisplayLanguage(new java.util.Locale(code)));
        }
        ui.show(ui.dialog().setTitle(Texts.t(this, Texts.LANGUAGE)).setItems(names.toArray(new String[0]), (d, which) -> {
            State.put(this, State.CHOICES, "language", codes.get(which));
            Texts.reset();
            recreate();
        }));
    }

    /** License texts the APK carries: port.json "licenses" (asset files with their titles, and
     *  folders ending in "/" whose files are named after themselves), and assets/licenses. */
    private List<Spec.License> licenses() {
        List<Spec.License> found = new ArrayList<>();
        AssetManager assets = getAssets();
        List<Spec.License> entries = new ArrayList<>(spec.licenses);
        boolean folder = false;
        for (Spec.License e : entries) folder |= e.path.equals("licenses/");
        if (!folder) entries.add(new Spec.License("licenses/", null));
        for (Spec.License entry : entries) {
            try {
                if (entry.path.endsWith("/")) {
                    String dir = entry.path.substring(0, entry.path.length() - 1);
                    String[] names = assets.list(dir);
                    if (names != null) for (String name : names) found.add(new Spec.License(dir + "/" + name, null));
                } else {
                    assets.open(entry.path).close();
                    found.add(entry);
                }
            } catch (IOException e) {
                /* not in this APK */
            }
        }
        return found;
    }

    /** A license's name for the player: its title, else its file name without the extension. */
    private String licenseTitle(Spec.License license) {
        String title = Texts.of(this, license.title);
        if (!title.isEmpty()) return title;
        String name = license.path.substring(license.path.lastIndexOf('/') + 1);
        int dot = name.lastIndexOf('.');
        return dot > 0 ? name.substring(0, dot) : name;
    }

    private void showLicenses(List<Spec.License> licenses) {
        String[] titles = new String[licenses.size()];
        for (int i = 0; i < titles.length; ++i) titles[i] = licenseTitle(licenses.get(i));
        ui.show(ui.dialog().setTitle(Texts.t(this, Texts.LICENSES)).setItems(titles, (d, which) -> {
            String text;
            try { text = Spec.asset(this, licenses.get(which).path); } catch (IOException e) { text = e.getMessage(); }
            ScrollView scroll = new ScrollView(this);
            TextView view = ui.label(text, 12, ui.text);
            view.setTypeface(Typeface.MONOSPACE);
            view.setPadding(ui.dp(16), ui.dp(8), ui.dp(16), ui.dp(8));
            view.setTextIsSelectable(true);
            scroll.addView(view);
            ui.show(ui.dialog().setTitle(titles[which]).setView(scroll).setPositiveButton(Texts.t(this, Texts.OK), null));
        }));
    }
}
