package com.port.simpsonshitandrun;

import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import androidx.activity.result.ActivityResultLauncher;
import androidx.activity.result.contract.ActivityResultContracts;
import androidx.appcompat.app.AppCompatActivity;
import org.json.JSONArray;
import org.json.JSONObject;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.concurrent.Executors;

public class MainActivity extends AppCompatActivity {
    private static final String PREFS = "shar_native_prefs";
    private static final String KEY_FS_PATH = "rom_fs_path";
    private static final String KEY_URI = "rom_saf_uri";
    private static final String KEY_NAME = "rom_display_name";
    private static final String KEY_SERIAL = "rom_serial";

    private JSONObject cfg;
    private String expectedSerial = "SLUS-20624";
    private TextView statusTv;
    private TextView progressTv;
    private ProgressBar progressBar;
    private Button playBtn;
    private Button copyBtn;
    private volatile boolean isCopying = false;
    private Uri pendingSafUri = null;
    private String pendingSafName = "";
    private long pendingSafSize = 0;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private ActivityResultLauncher<String[]> pickerLauncher;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        CrashLogger.install(this);
        CrashLogger.exportNativeCrashIfExists(this);
        initSafeDirectories();
        loadConfig();

        pickerLauncher = registerForActivityResult(
            new ActivityResultContracts.OpenDocument(),
            uri -> {
                if (uri != null) {
                    try {
                        getContentResolver().takePersistableUriPermission(
                            uri, Intent.FLAG_GRANT_READ_URI_PERMISSION
                        );
                    } catch (Exception ignored) {}
                    handleSelectedUri(uri);
                }
            }
        );

        buildUi();
        refreshStatus();
    }

    private void initSafeDirectories() {
        String[] subdirs = {"system", "saves", "roms", "logs"};
        File internal = getFilesDir();
        if (internal != null) {
            for (String s : subdirs) {
                File d = new File(internal, s);
                if (!d.exists()) d.mkdirs();
            }
        }
        File external = getExternalFilesDir(null);
        if (external != null) {
            for (String s : subdirs) {
                File d = new File(external, s);
                if (!d.exists()) d.mkdirs();
            }
        }
    }

    private void loadConfig() {
        try (InputStream is = getAssets().open("launcher_config.json");
             ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
            byte[] buf = new byte[4096];
            int n;
            while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
            cfg = new JSONObject(bos.toString("UTF-8"));
        } catch (Exception e) {
            cfg = new JSONObject();
            CrashLogger.logLine(this, "CFG", "Gagal baca config: " + e.getMessage());
        }
        expectedSerial = cfg.optString("serial_id", "SLUS-20624");
    }

    private int parseColorSafe(String key, String fallback) {
        try { return Color.parseColor(cfg.optString(key, fallback)); }
        catch (Exception e) { return Color.parseColor(fallback); }
    }

    private int dp(int v) {
        return (int) TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()
        );
    }

    private GradientDrawable comicBox(int fill, int border, int radiusDp, int strokeDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(radiusDp));
        gd.setStroke(dp(strokeDp), border);
        return gd;
    }

    private void buildUi() {
        int bgCol = parseColorSafe("bg_color", "#0F172A");
        int yelCol = parseColorSafe("primary_color", "#FED41D");
        int cardCol = parseColorSafe("secondary_color", "#1E293B");
        int skyCol = parseColorSafe("accent_color", "#38BDF8");
        int txtCol = parseColorSafe("text_color", "#F8FAFC");
        int pinkCol = Color.parseColor("#EC4899");
        int inkCol = Color.parseColor("#020617");

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(bgCol);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(18), dp(18), dp(28));
        scroll.addView(root);

        ImageView banner = new ImageView(this);
        banner.setImageResource(R.drawable.splash_bg);
        banner.setScaleType(ImageView.ScaleType.CENTER_CROP);
        LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(200)
        );
        bLp.bottomMargin = dp(14);
        banner.setLayoutParams(bLp);
        root.addView(banner);

        TextView titleTv = new TextView(this);
        titleTv.setText(cfg.optString("game_title", "The Simpsons: Hit & Run"));
        titleTv.setTextColor(yelCol);
        titleTv.setTextSize(25);
        titleTv.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(titleTv);

        TextView subTv = new TextView(this);
        subTv.setText("NATIVE ARM64  •  " + expectedSerial + "  •  " + cfg.optString("region", "NTSC-U"));
        subTv.setTextColor(skyCol);
        subTv.setTextSize(13);
        subTv.setPadding(0, dp(4), 0, dp(14));
        root.addView(subTv);

        LinearLayout statusCard = new LinearLayout(this);
        statusCard.setOrientation(LinearLayout.VERTICAL);
        statusCard.setPadding(dp(14), dp(14), dp(14), dp(14));
        statusCard.setBackground(comicBox(cardCol, yelCol, 14, 2));
        LinearLayout.LayoutParams scLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        );
        scLp.bottomMargin = dp(12);
        statusCard.setLayoutParams(scLp);

        statusTv = new TextView(this);
        statusTv.setTextColor(txtCol);
        statusTv.setTextSize(14);
        statusCard.addView(statusTv);

        progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setMax(100);
        progressBar.setVisibility(View.GONE);
        LinearLayout.LayoutParams pbLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(14)
        );
        pbLp.topMargin = dp(10);
        progressBar.setLayoutParams(pbLp);
        statusCard.addView(progressBar);

        progressTv = new TextView(this);
        progressTv.setTextColor(yelCol);
        progressTv.setTextSize(12);
        progressTv.setVisibility(View.GONE);
        statusCard.addView(progressTv);

        root.addView(statusCard);

        playBtn = new Button(this);
        playBtn.setText("MAINKAN SEKARANG (NATIVE)");
        playBtn.setTextColor(inkCol);
        playBtn.setTextSize(16);
        playBtn.setTypeface(Typeface.DEFAULT_BOLD);
        playBtn.setBackground(comicBox(yelCol, inkCol, 12, 2));
        LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(54)
        );
        pLp.bottomMargin = dp(10);
        playBtn.setLayoutParams(pLp);
        playBtn.setOnClickListener(v -> launchNativeGame());
        root.addView(playBtn);

        Button pickBtn = new Button(this);
        pickBtn.setText("PILIH FILE ISO / CHD");
        pickBtn.setTextColor(txtCol);
        pickBtn.setTypeface(Typeface.DEFAULT_BOLD);
        pickBtn.setBackground(comicBox(cardCol, skyCol, 12, 2));
        LinearLayout.LayoutParams pkLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(48)
        );
        pkLp.bottomMargin = dp(10);
        pickBtn.setLayoutParams(pkLp);
        pickBtn.setOnClickListener(v -> {
            if (!isCopying) pickerLauncher.launch(new String[]{"*/*"});
        });
        root.addView(pickBtn);

        copyBtn = new Button(this);
        copyBtn.setText("SALIN ISO TERPILIH KE FOLDER NATIVE");
        copyBtn.setTextColor(txtCol);
        copyBtn.setTypeface(Typeface.DEFAULT_BOLD);
        copyBtn.setBackground(comicBox(pinkCol, inkCol, 12, 2));
        copyBtn.setVisibility(View.GONE);
        LinearLayout.LayoutParams cpLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(48)
        );
        cpLp.bottomMargin = dp(14);
        copyBtn.setLayoutParams(cpLp);
        copyBtn.setOnClickListener(v -> startCopyPendingSaf());
        root.addView(copyBtn);

        // Info & Kontrol Ringkas
        LinearLayout infoCard = new LinearLayout(this);
        infoCard.setOrientation(LinearLayout.VERTICAL);
        infoCard.setPadding(dp(14), dp(14), dp(14), dp(14));
        infoCard.setBackground(comicBox(cardCol, Color.DKGRAY, 12, 1));
        root.addView(infoCard);

        TextView headTv = new TextView(this);
        headTv.setText("Folder ROM Native & Kontrol DS2");
        headTv.setTextColor(yelCol);
        headTv.setTextSize(14);
        headTv.setTypeface(Typeface.DEFAULT_BOLD);
        headTv.setPadding(0, 0, 0, dp(6));
        infoCard.addView(headTv);

        File romDir = getExternalFilesDir("roms");
        StringBuilder sb = new StringBuilder();
        sb.append("• Tanpa duplikasi file, taruh ISO/CHD langsung di:\n")
          .append(romDir != null ? romDir.getAbsolutePath() : "/Android/data/" + getPackageName() + "/files/roms")
          .append("\n\n• Mapping tombol cepat Hit & Run:\n")
          .append("  Left Analog: Kemudi / Jalan  |  Right Analog: Kamera\n")
          .append("  X (Biru): Gas / Lompat  |  Kotak (Pink): Rem / Tendang\n")
          .append("  Segitiga (Hijau): Naik/Turun Mobil  |  O (Merah): Klakson\n")
          .append("  R1/L1: Rem Tangan / Reset Kamera\n\n");

        JSONArray notes = cfg.optJSONArray("compat_notes");
        if (notes != null) {
            for (int i = 0; i < notes.length(); i++) {
                sb.append("• ").append(notes.optString(i)).append("\n");
            }
        }
        TextView bodyTv = new TextView(this);
        bodyTv.setText(sb.toString());
        bodyTv.setTextColor(txtCol);
        bodyTv.setTextSize(13);
        infoCard.addView(bodyTv);

        String wm = cfg.optString("watermark_text", "");
        if (!wm.isEmpty()) {
            TextView wmTv = new TextView(this);
            wmTv.setText(wm);
            wmTv.setTextColor(Color.LTGRAY);
            wmTv.setTextSize(12);
            wmTv.setGravity(Gravity.CENTER);
            wmTv.setPadding(0, dp(18), 0, 0);
            root.addView(wmTv);
        }

        setContentView(scroll);
    }

    private String tryResolveReadablePath(Uri uri) {
        try {
            if (DocumentsContract.isDocumentUri(this, uri)
                    && "com.android.externalstorage.documents".equals(uri.getAuthority())) {
                String docId = DocumentsContract.getDocumentId(uri);
                String[] parts = docId.split(":", 2);
                if (parts.length == 2 && "primary".equalsIgnoreCase(parts[0])) {
                    File f = new File(Environment.getExternalStorageDirectory(), parts[1]);
                    if (f.exists() && f.canRead()) {
                        return f.getAbsolutePath();
                    }
                }
            }
        } catch (Exception ignored) {}
        return null;
    }

    private File findLocalRomInExtDir() {
        File dir = getExternalFilesDir("roms");
        if (dir == null || !dir.exists()) return null;
        File[] files = dir.listFiles();
        if (files == null) return null;
        for (File f : files) {
            String n = f.getName().toLowerCase(Locale.US);
            if (f.isFile() && (n.endsWith(".iso") || n.endsWith(".chd"))) return f;
        }
        return null;
    }

    private void handleSelectedUri(Uri uri) {
        IsoInspector.Result r = IsoInspector.inspect(this, uri);
        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        SharedPreferences.Editor ed = sp.edit()
            .putString(KEY_URI, uri.toString())
            .putString(KEY_NAME, r.displayName)
            .putString(KEY_SERIAL, r.serialId);

        String directPath = tryResolveReadablePath(uri);
        if (directPath != null) {
            ed.putString(KEY_FS_PATH, directPath).apply();
            pendingSafUri = null;
            copyBtn.setVisibility(View.GONE);
            Toast.makeText(this, "Siap langsung dijalankan: " + r.displayName, Toast.LENGTH_SHORT).show();
        } else {
            ed.apply();
            pendingSafUri = uri;
            pendingSafName = r.displayName.replaceAll("[^A-Za-z0-9._-]", "_");
            pendingSafSize = r.sizeBytes;
            copyBtn.setVisibility(View.VISIBLE);
            Toast.makeText(this, "Android membatasi path langsung. Tekan tombol pink untuk menyalin sekali ke folder native.", Toast.LENGTH_LONG).show();
        }

        if (!r.isChd && !"UNKNOWN".equals(r.serialId) && !r.serialId.equalsIgnoreCase(expectedSerial)) {
            Toast.makeText(this, "Catatan: Serial ISO (" + r.serialId + ") berbeda dengan target (" + expectedSerial + "). Game tetap bisa dijalankan.", Toast.LENGTH_LONG).show();
        }
        refreshStatus();
    }

    private void startCopyPendingSaf() {
        if (isCopying || pendingSafUri == null) return;
        File romDir = getExternalFilesDir("roms");
        if (romDir == null) return;
        if (!romDir.exists()) romDir.mkdirs();

        if (pendingSafSize > 0 && romDir.getUsableSpace() < pendingSafSize + (64L * 1024 * 1024)) {
            Toast.makeText(this, "Ruang penyimpanan tidak cukup untuk menyalin ISO.", Toast.LENGTH_LONG).show();
            return;
        }

        final Uri srcUri = pendingSafUri;
        final String safeName = pendingSafName.isEmpty() ? "simpsons_hit_and_run.iso" : pendingSafName;
        final File dstFile = new File(romDir, safeName);
        isCopying = true;
        copyBtn.setEnabled(false);
        playBtn.setEnabled(false);
        progressBar.setVisibility(View.VISIBLE);
        progressBar.setProgress(0);
        progressTv.setVisibility(View.VISIBLE);
        progressTv.setText("Menyalin " + safeName + " (0%)...");

        Executors.newSingleThreadExecutor().execute(() -> {
            long totalRead = 0;
            byte[] buf = new byte[1024 * 1024];
            try (InputStream is = getContentResolver().openInputStream(srcUri);
                 FileOutputStream fos = new FileOutputStream(dstFile)) {
                if (is == null) throw new IllegalStateException("Tidak bisa membuka stream ISO.");
                int n;
                int lastPct = -1;
                while ((n = is.read(buf)) > 0) {
                    fos.write(buf, 0, n);
                    totalRead += n;
                    if (pendingSafSize > 0) {
                        int pct = (int) Math.min(100, (totalRead * 100L) / pendingSafSize);
                        if (pct != lastPct) {
                            lastPct = pct;
                            final int p = pct;
                            mainHandler.post(() -> {
                                progressBar.setProgress(p);
                                progressTv.setText("Menyalin " + safeName + " (" + p + "%)...");
                            });
                        }
                    }
                }
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putString(KEY_FS_PATH, dstFile.getAbsolutePath())
                    .putString(KEY_NAME, safeName)
                    .apply();
                mainHandler.post(() -> {
                    isCopying = false;
                    pendingSafUri = null;
                    copyBtn.setVisibility(View.GONE);
                    copyBtn.setEnabled(true);
                    playBtn.setEnabled(true);
                    progressBar.setProgress(100);
                    progressTv.setText("Selesai disalin! Siap dimainkan native.");
                    Toast.makeText(this, "ISO berhasil disalin ke folder native.", Toast.LENGTH_SHORT).show();
                    refreshStatus();
                });
            } catch (Exception e) {
                if (dstFile.exists()) dstFile.delete();
                CrashLogger.logLine(this, "COPY_ISO", e.toString());
                mainHandler.post(() -> {
                    isCopying = false;
                    copyBtn.setEnabled(true);
                    playBtn.setEnabled(true);
                    progressTv.setText("Gagal menyalin: " + e.getMessage());
                    Toast.makeText(this, "Gagal menyalin ISO: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        });
    }

    private String getActiveRomPath() {
        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        String saved = sp.getString(KEY_FS_PATH, "");
        if (!saved.isEmpty()) {
            File f = new File(saved);
            if (f.exists() && f.canRead()) return f.getAbsolutePath();
        }
        File local = findLocalRomInExtDir();
        return local != null ? local.getAbsolutePath() : "";
    }

    private void refreshStatus() {
        String active = getActiveRomPath();
        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        String serial = sp.getString(KEY_SERIAL, "");
        if (!active.isEmpty()) {
            File f = new File(active);
            double gb = f.length() / (1024.0 * 1024.0 * 1024.0);
            statusTv.setText(String.format(Locale.US,
                "SIAP JALAN (Native): %s\nUkuran: %.2f GB  |  Serial: %s",
                f.getName(), gb, serial.isEmpty() ? expectedSerial : serial));
        } else if (pendingSafUri != null) {
            statusTv.setText("Disc dipilih: " + pendingSafName + "\nTekan 'SALIN ISO TERPILIH KE FOLDER NATIVE' agar core C++ bisa membacanya.");
        } else {
            statusTv.setText("Belum ada ISO/CHD siap pakai.\nTekan 'PILIH FILE ISO / CHD' atau salin manual ke folder ROM native.");
        }
    }

    private void launchNativeGame() {
        if (isCopying) return;
        String romPath = getActiveRomPath();
        if (romPath.isEmpty()) {
            Toast.makeText(this, "Pilih dan siapkan file ISO/CHD terlebih dahulu.", Toast.LENGTH_LONG).show();
            return;
        }
        try {
            File marker = new File(getFilesDir(), "selected_rom.txt");
            try (FileOutputStream fos = new FileOutputStream(marker)) {
                fos.write(romPath.getBytes(StandardCharsets.UTF_8));
            }
        } catch (Exception e) {
            CrashLogger.logLine(this, "MARKER", e.toString());
        }
        startActivity(new Intent(this, NativeGameActivity.class));
    }
}
