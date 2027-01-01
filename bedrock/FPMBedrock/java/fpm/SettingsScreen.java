package fpm;

import android.app.Activity;
import android.app.AlertDialog;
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

    private static AlertDialog dialog;
    private Activity activity;
    private final Map<String, String> cfg = new HashMap<>();

    public static void open() { new Handler(Looper.getMainLooper()).post(new SettingsScreen()); }

    public void run() {
        try {
            activity = currentActivity();
            if (activity == null || (dialog != null && dialog.isShowing())) return;
            ScrollView scroll = new ScrollView(activity);
            dialog = new AlertDialog.Builder(activity).setTitle("First Person Model")
                    .setView(scroll).setPositiveButton("Done", null).create();
            build(scroll);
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
        check(box, "enabledByDefault", "Enabled on game start");
        check(box, "noDither", "Disable mob dithering");
        header(box, "Body offset (cm)");
        slider(box, "xOffset", "Standing", 40);
        slider(box, "sneakXOffset", "Sneaking", 40);
        slider(box, "sitXOffset", "Sitting", 40);
        header(box, "Camera offset (cm, 0 = default)");
        slider(box, "camOffX", "Right / left", 100);
        slider(box, "camOffY", "Up / down", 100);

        header(box, "Vanilla Hands");
        final String[] modes = {"Off", "All", "All double", "Items"};
        final int mode = Integer.parseInt(cfg.get("handsMode"));
        button(box, "Mode: " + modes[mode], v -> set(scroll, "handsMode", String.valueOf((mode + 1) % 4)));
        check(box, "naturalArms", "Natural arm swing");
        check(box, "readHeld", "Read held item (test)");
        check(box, "dynamicMode", "Dynamic (body arms when looking down)");
        button(box, "Items\u2026  (vanilla hands / disable mod)", v -> itemMenu(""));

        header(box, "Hidden layers");
        check(box, "hideJacket", "Jacket");
        check(box, "hideSleeves", "Sleeves");
        check(box, "hidePants", "Pants");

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
        final AlertDialog menu = new AlertDialog.Builder(activity).setTitle("Items")
                .setView(scroll).setPositiveButton("Back", null).create();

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
            final Button b = new Button(activity);
            b.setAllCaps(false);
            b.setText(id + "\n[ " + names[now[0]] + " ]");
            b.setOnClickListener(v -> {
                now[0] = (now[0] + 1) % 3;
                setState(id, now[0]);
                b.setText(id + "\n[ " + names[now[0]] + " ]");
            });
            box.addView(b);
        }
        menu.show();
    }

    private void header(LinearLayout box, String text) {
        TextView t = new TextView(activity);
        t.setText(text);
        t.setTextSize(18);
        t.setPadding(0, 24, 0, 8);
        box.addView(t);
    }

    private void button(LinearLayout box, String text, View.OnClickListener click) {
        Button b = new Button(activity);
        b.setText(text);
        b.setAllCaps(false);
        b.setOnClickListener(click);
        box.addView(b);
    }

    private void check(LinearLayout box, final String key, String label) {
        CheckBox c = new CheckBox(activity);
        c.setText(label);
        c.setChecked("true".equals(cfg.get(key)));
        c.setOnCheckedChangeListener((v, on) -> nativeSet(key, String.valueOf(on)));
        box.addView(c);
    }

    private void slider(LinearLayout box, final String key, final String label, final int range) {
        final TextView t = new TextView(activity);
        SeekBar bar = new SeekBar(activity);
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
