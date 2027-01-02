package fpm;

import android.app.Activity;
import android.app.Dialog;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.widget.*;
import java.util.*;

/** Settings screen. Every value is read from native when (re)built, so nothing goes stale. */
public final class SettingsScreen implements Runnable {
    static native String nativeGet();
    static native String nativeHeld();
    static native void nativeSet(String key, String value);

    private static final int BG = 0xF2141619, CARD = 0xFF1F2328, CHIP = 0xFF2C3238, ACCENT = 0xFF4ADE80,
            TEXT = 0xFFECEFF1, MUTED = 0xFF8B949E;
    private static final String[] TABS = {"General", "Camera", "Hands", "Items"};
    private static final String[] STATES = {"Normal", "Vanilla hands", "Disable mod"};

    private static Dialog dialog;
    private Activity activity;
    private LinearLayout tabs, page;
    private ScrollView scroll;
    private final Map<String, String> cfg = new HashMap<>();
    private int tab;
    private String addon; // null = addon list

    public static void open() { new Handler(Looper.getMainLooper()).post(new SettingsScreen()); }

    public void run() {
        try {
            activity = currentActivity();
            if (activity == null || (dialog != null && dialog.isShowing())) return;
            dialog = new Dialog(activity, android.R.style.Theme_Translucent_NoTitleBar_Fullscreen);
            LinearLayout root = column();
            root.setBackgroundColor(BG);
            root.setPadding(dp(20), dp(10), dp(20), dp(10));
            LinearLayout top = row();
            top.addView(label("First Person Model", 16, TEXT), new LinearLayout.LayoutParams(0, -2, 1f));
            top.addView(chip("Done", false, v -> dialog.dismiss()));
            root.addView(top);
            tabs = row();
            root.addView(tabs);
            scroll = new ScrollView(activity);
            page = column();
            scroll.addView(page);
            root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1f));
            dialog.setContentView(root);
            show(true);
            dialog.show();
        } catch (Throwable t) {
            android.util.Log.e("FPM", "settings screen failed", t);
        }
    }

    private static Activity currentActivity() throws Exception {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object thread = at.getMethod("currentActivityThread").invoke(null);
        java.lang.reflect.Field list = at.getDeclaredField("mActivities");
        list.setAccessible(true);
        for (Object record : ((Map<?, ?>) list.get(thread)).values()) {
            java.lang.reflect.Field paused = record.getClass().getDeclaredField("paused");
            paused.setAccessible(true);
            if (paused.getBoolean(record)) continue;
            java.lang.reflect.Field a = record.getClass().getDeclaredField("activity");
            a.setAccessible(true);
            return (Activity) a.get(record);
        }
        return null;
    }

    private void show(boolean top) {
        cfg.clear();
        for (String line : nativeGet().split("\n")) {
            int eq = line.indexOf('=');
            if (eq > 0) cfg.put(line.substring(0, eq), line.substring(eq + 1));
        }
        final int y = top ? 0 : scroll.getScrollY();
        tabs.removeAllViews();
        for (int i = 0; i < TABS.length; i++) {
            final int n = i;
            tabs.addView(chip(TABS[i], i == tab, v -> { tab = n; addon = null; show(true); }),
                    new LinearLayout.LayoutParams(0, -2, 1f));
        }
        page.removeAllViews();
        if (tab == 0) general(); else if (tab == 1) camera(); else if (tab == 2) hands(); else items();
        scroll.post(() -> scroll.scrollTo(0, y));
    }

    private void general() {
        toggle("enabled", "Enabled");
        toggle("enabledByDefault", "Enabled on start");
        toggle("noDither", "No mob dithering");
        toggle("hideJacket", "Hide jacket");
        toggle("hideSleeves", "Hide sleeves");
        toggle("hidePants", "Hide pants");
    }

    private void camera() {
        slider("modelSize", "Body size %", 50, 120);
        slider("camOffY", "Camera height", -100, 100);
        slider("camOffX", "Camera right", -100, 100);
        slider("camSneakY", "Extra height: sneaking", -150, 150);
        slider("camSwimY", "Extra height: swimming", -150, 150);
        slider("camSitY", "Extra height: sitting", -150, 150);
        slider("xOffset", "Distance: standing", -40, 40);
        slider("sneakXOffset", "Distance: sneaking", -40, 40);
        slider("sitXOffset", "Distance: sitting", -40, 40);
    }

    private void hands() {
        final String[] modes = {"Off", "All", "All double", "Items"};
        final int mode = Integer.parseInt(cfg.get("handsMode"));
        line("Vanilla hands", modes[mode], mode != 0, v -> set("handsMode", String.valueOf((mode + 1) % 4)));
        toggle("dynamicMode", "Dynamic (body arms when looking down)");
        if (mode == 0) page.addView(label("Dynamic needs Vanilla hands to be something other than Off.", 11, MUTED));
        toggle("skipSwimming", "Skip while swimming");
        toggle("naturalArms", "Natural arm swing");
        toggle("itemRead", "Read held item");
    }

    private Set<String> list(String key) {
        Set<String> set = new LinkedHashSet<>();
        String v = cfg.get(key);
        if (v != null) for (String s : v.split("[, ]+")) if (!s.isEmpty()) set.add(s);
        return set;
    }

    private static String space(String id) {
        int c = id.indexOf(':');
        return c < 0 ? "minecraft" : id.substring(0, c);
    }

    // rule for exactly this id (an item, or "addon:*"); -1 = no own rule
    private int rule(String id) {
        if (list("normalItems").contains(id)) return 0;
        if (list("disableItems").contains(id)) return 2;
        return list("autoVanillaHands").contains(id) ? 1 : -1;
    }

    private void setRule(String id, int state) {
        String[] keys = {"normalItems", "autoVanillaHands", "disableItems"};
        for (int i = 0; i < 3; i++) {
            Set<String> set = list(keys[i]);
            set.remove(id);
            if (state == i) set.add(id);
            nativeSet(keys[i], String.join(",", set));
        }
        show(false);
    }

    // item rows cycle: follow addon -> normal -> vanilla hands -> disable
    private void itemRow(final String id) {
        final int own = rule(id), inherited = Math.max(0, rule(space(id) + ":*"));
        String value = own < 0 ? "Addon default (" + STATES[inherited] + ")" : STATES[own];
        line(id.substring(id.indexOf(':') + 1), value, own > 0, v -> setRule(id, own >= 2 ? -1 : own + 1));
    }

    private void items() {
        Set<String> ids = new TreeSet<>();
        String held = nativeHeld();
        if (!held.isEmpty()) ids.add(held);
        for (String key : new String[] {"seenItems", "normalItems", "autoVanillaHands", "disableItems"})
            for (String id : list(key))
                if (!id.endsWith(":*")) ids.add(id.indexOf(':') < 0 ? "minecraft:" + id : id);

        if (addon == null) {
            page.addView(label("Addons. Hold an item once and it appears here.", 11, MUTED));
            Map<String, Integer> count = new TreeMap<>();
            for (String id : ids) count.merge(space(id), 1, Integer::sum);
            for (String key : new String[] {"autoVanillaHands", "disableItems"})
                for (String id : list(key)) if (id.endsWith(":*")) count.putIfAbsent(space(id), 0);
            for (final Map.Entry<String, Integer> e : count.entrySet()) {
                int r = Math.max(0, rule(e.getKey() + ":*"));
                line(e.getKey() + "  (" + e.getValue() + ")", STATES[r] + "  \u203a", r > 0,
                        v -> { addon = e.getKey(); show(true); });
            }
            return;
        }
        page.addView(chip("\u2039 All addons", false, v -> { addon = null; show(true); }));
        final int all = Math.max(0, rule(addon + ":*"));
        line("Whole addon", STATES[all], all > 0, v -> setRule(addon + ":*", (all + 1) % 3));
        page.addView(label("Items", 12, ACCENT));
        for (String id : ids) if (space(id).equals(addon)) itemRow(id);
        final EditText input = new EditText(activity);
        input.setHint("add item name");
        input.setSingleLine(true);
        input.setTextColor(TEXT);
        input.setHintTextColor(MUTED);
        input.setTextSize(13);
        page.addView(input);
        page.addView(chip("Add", false, v -> {
            String name = input.getText().toString().trim().toLowerCase(Locale.ROOT);
            if (!name.isEmpty()) setRule(name.indexOf(':') < 0 ? addon + ":" + name : name, 0);
        }));
    }

    private void set(String key, String value) {
        nativeSet(key, value);
        show(false);
    }

    private int dp(int v) { return Math.round(v * activity.getResources().getDisplayMetrics().density); }

    private LinearLayout column() {
        LinearLayout l = new LinearLayout(activity);
        l.setOrientation(LinearLayout.VERTICAL);
        return l;
    }

    private LinearLayout row() {
        LinearLayout l = new LinearLayout(activity);
        l.setGravity(Gravity.CENTER_VERTICAL);
        return l;
    }

    private TextView label(String value, int size, int color) {
        TextView t = new TextView(activity);
        t.setText(value);
        t.setTextSize(size);
        t.setTextColor(color);
        t.setPadding(0, dp(4), 0, dp(4));
        return t;
    }

    private GradientDrawable round(int color) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(dp(8));
        return g;
    }

    private TextView chip(String value, boolean on, View.OnClickListener click) {
        TextView t = label(value, 12, on ? 0xFF08130C : TEXT);
        t.setGravity(Gravity.CENTER);
        t.setPadding(dp(12), dp(6), dp(12), dp(6));
        t.setBackground(round(on ? ACCENT : CHIP));
        t.setOnClickListener(click);
        return t;
    }

    private void card(View v) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-1, -2);
        p.setMargins(0, dp(3), 0, dp(3));
        page.addView(v, p);
    }

    private void line(String name, String value, boolean on, View.OnClickListener click) {
        LinearLayout r = row();
        r.setBackground(round(CARD));
        r.setPadding(dp(12), dp(6), dp(8), dp(6));
        r.addView(label(name, 13, TEXT), new LinearLayout.LayoutParams(0, -2, 1f));
        r.addView(chip(value, on, click));
        r.setOnClickListener(click);
        card(r);
    }

    private void toggle(final String key, String name) {
        final boolean on = "true".equals(cfg.get(key));
        line(name, on ? "On" : "Off", on, v -> set(key, String.valueOf(!on)));
    }

    private void slider(final String key, final String name, final int min, int max) {
        LinearLayout box = column();
        box.setBackground(round(CARD));
        box.setPadding(dp(12), dp(6), dp(12), dp(6));
        final int value = Integer.parseInt(cfg.get(key));
        final TextView t = label(name + "   " + value, 13, TEXT);
        SeekBar bar = new SeekBar(activity);
        bar.setMax(max - min);
        bar.setProgress(value - min);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar s, int p, boolean user) {
                if (!user) return;
                t.setText(name + "   " + (p + min));
                nativeSet(key, String.valueOf(p + min));
            }
            public void onStartTrackingTouch(SeekBar s) {}
            public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(t);
        box.addView(bar);
        card(box);
    }
}
