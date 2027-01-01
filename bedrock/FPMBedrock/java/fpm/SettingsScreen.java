package fpm;

import android.app.Activity;
import android.app.Dialog;
import android.graphics.Typeface;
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

    private static Dialog dialog;
    private Activity activity;
    private final Map<String, String> cfg = new HashMap<>();

    public static void open() { new Handler(Looper.getMainLooper()).post(new SettingsScreen()); }

    public void run() {
        try {
            activity = currentActivity();
            if (activity == null || (dialog != null && dialog.isShowing())) return;
            ScrollView scroll = new ScrollView(activity);
            dialog = screen("First Person Model", scroll);
            build(scroll);
            dialog.show();
        } catch (Throwable t) {
            android.util.Log.e("FPM", "settings screen failed", t);
        }
    }

    // Java-edition look: dimmed game, centred title, stone buttons, "Done" at the bottom.
    private Dialog screen(String title, ScrollView scroll) {
        final Dialog d = new Dialog(activity, android.R.style.Theme_Translucent_NoTitleBar_Fullscreen);
        LinearLayout root = new LinearLayout(activity);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xD0101010);
        root.setPadding(48, 24, 48, 24);
        TextView t = text(title, 20);
        root.addView(t);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        button(root, "Done", v -> d.dismiss());
        d.setContentView(root);
        return d;
    }

    private TextView text(String value, int size) {
        TextView t = new TextView(activity);
        t.setText(value);
        style(t, size);
        t.setPadding(0, 16, 0, 12);
        return t;
    }

    private static void style(TextView t, int size) {
        t.setTextSize(size);
        t.setTextColor(0xFFFFFFFF);
        t.setShadowLayer(0.1f, 3f, 3f, 0xFF3F3F3F);
        t.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        t.setGravity(Gravity.CENTER);
    }

    private static GradientDrawable stone(int fill) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setStroke(4, 0xFF000000);
        return g;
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

    private void build(final ScrollView scroll) {
        cfg.clear();
        for (String line : nativeGet().split("\n")) {
            int eq = line.indexOf('=');
            if (eq > 0) cfg.put(line.substring(0, eq), line.substring(eq + 1));
        }
        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(32, 16, 32, 16);

        header(box, "General");
        check(box, "enabled", "Enabled");
        check(box, "enabledByDefault", "Enabled on start");
        check(box, "noDither", "No mob dithering");
        header(box, "Body offset (cm)");
        slider(box, "xOffset", "Standing", 40);
        slider(box, "sneakXOffset", "Sneaking", 40);
        slider(box, "sitXOffset", "Sitting", 40);
        header(box, "Camera height (cm, 0 = vanilla)");
        slider(box, "camOffX", "Right / left", 100);
        slider(box, "camOffY", "All poses", 100);
        slider(box, "camSneakY", "Sneaking", 150);
        slider(box, "camSwimY", "Swimming", 150);
        slider(box, "camSitY", "Sitting", 150);
        slider(box, "camSleepY", "Sleeping", 150);

        header(box, "Vanilla Hands");
        final String[] modes = {"Off", "All", "All double", "Items"};
        final int mode = Integer.parseInt(cfg.get("handsMode"));
        button(box, "Mode: " + modes[mode], v -> set(scroll, "handsMode", String.valueOf((mode + 1) % 4)));
        check(box, "dynamicMode", "Dynamic hands");
        check(box, "skipSwimming", "Skip while swimming");
        check(box, "naturalArms", "Natural arm swing");
        check(box, "itemRead", "Read held item");
        button(box, "Items\u2026", v -> itemMenu(""));

        header(box, "Hidden layers");
        check(box, "hideJacket", "Hide jacket");
        check(box, "hideSleeves", "Hide sleeves");
        check(box, "hidePants", "Hide pants");

        final int y = scroll.getScrollY();
        scroll.removeAllViews();
        scroll.addView(box);
        scroll.post(() -> scroll.scrollTo(0, y));
    }

    private void set(ScrollView scroll, String key, String value) {
        nativeSet(key, value);
        build(scroll);
    }

    private static final String[] PRESETS = ("torch,soul_torch,lantern,shield,bow,crossbow,trident,mace,"
            + "spyglass,filled_map,compass,recovery_compass,clock,fishing_rod,elytra,totem_of_undying,"
            + "wooden_sword,stone_sword,iron_sword,diamond_sword,netherite_sword,iron_pickaxe,diamond_pickaxe,"
            + "iron_axe,diamond_axe,goat_horn,brush,ender_pearl,snowball").split(",");

    private Set<String> load(String key) {
        Set<String> set = new LinkedHashSet<>();
        for (String line : nativeGet().split("\n"))
            if (line.startsWith(key + "="))
                for (String s : line.substring(key.length() + 1).split("[, ]+")) if (!s.isEmpty()) set.add(s);
        return set;
    }

    private static String bare(String id) { return id.substring(id.indexOf(':') + 1); }

    private static boolean has(Set<String> set, String id) { return set.contains(id) || set.contains(bare(id)); }

    // 0 normal, 1 vanilla hands, 2 mod disabled
    private void setState(String id, int state) {
        String[] keys = {"autoVanillaHands", "disableItems"};
        for (int i = 0; i < 2; i++) {
            Set<String> set = load(keys[i]);
            set.remove(id);
            set.remove(bare(id));
            if (state == i + 1) set.add(id);
            nativeSet(keys[i], String.join(",", set));
        }
    }

    private static int state(Set<String> hands, Set<String> off, String id) {
        return has(off, id) ? 2 : has(hands, id) ? 1 : 0;
    }

    private void itemMenu(String query) {
        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(32, 16, 32, 16);
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(box);
        final Dialog menu = screen("Items: tap to change", scroll);

        final EditText input = new EditText(activity);
        input.setHint("search, or type an id like ns:item");
        input.setSingleLine(true);
        input.setText(query);
        box.addView(input);
        button(box, "Search", v -> {
            menu.dismiss();
            itemMenu(input.getText().toString().trim().toLowerCase(Locale.ROOT));
        });

        final Set<String> hands = load("autoVanillaHands"), off = load("disableItems");
        Set<String> ids = new LinkedHashSet<>();
        String held = nativeHeld();
        if (!held.isEmpty()) ids.add(held);
        ids.addAll(off);
        ids.addAll(hands);
        ids.addAll(load("seenItems"));
        for (String p : PRESETS) ids.add("minecraft:" + p);
        if (query.contains(":")) ids.add(query);

        final String[] names = {"Normal", "Vanilla Hands", "Disable Mod"};
        Set<String> shown = new HashSet<>();
        for (final String id : ids) {
            if (!id.contains(query) || !shown.add(bare(id))) continue;
            final int[] now = {state(hands, off, id)};
            final Button b = button(box, "", null);
            b.setText(id + "\n[ " + names[now[0]] + " ]");
            b.setOnClickListener(v -> {
                now[0] = (now[0] + 1) % 3;
                setState(id, now[0]);
                b.setText(id + "\n[ " + names[now[0]] + " ]");
            });
        }
        menu.show();
    }

    private void header(LinearLayout box, String value) {
        TextView t = text(value, 16);
        t.setTextColor(0xFFFFFF55);
        box.addView(t);
    }

    private Button button(LinearLayout box, String value, View.OnClickListener click) {
        Button b = new Button(activity);
        b.setText(value);
        b.setAllCaps(false);
        style(b, 14);
        b.setBackground(stone(0xFF6E6E6E));
        b.setOnClickListener(click);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-1, -2);
        p.setMargins(0, 6, 0, 6);
        box.addView(b, p);
        return b;
    }

    private void check(LinearLayout box, final String key, final String label) {
        final boolean[] on = {"true".equals(cfg.get(key))};
        final Button b = button(box, label + ": " + (on[0] ? "ON" : "OFF"), null);
        b.setOnClickListener(v -> {
            on[0] = !on[0];
            nativeSet(key, String.valueOf(on[0]));
            b.setText(label + ": " + (on[0] ? "ON" : "OFF"));
        });
    }

    private void slider(LinearLayout box, final String key, final String label, final int range) {
        final TextView t = text("", 14);
        SeekBar bar = new SeekBar(activity);
        bar.setBackground(stone(0xFF2B2B2B));
        int value = Integer.parseInt(cfg.get(key));
        t.setText(label + ": " + value);
        bar.setMax(range * 2);
        bar.setProgress(value + range);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar s, int p, boolean user) {
                if (!user) return;
                t.setText(label + ": " + (p - range));
                nativeSet(key, String.valueOf(p - range));
            }
            public void onStartTrackingTouch(SeekBar s) {}
            public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(t);
        box.addView(bar);
    }
}
