package com.campus.plug;

import android.content.Context;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * 指令卡片配置：全部来自 assets/commands.json。
 * 以后加功能 = 在 JSON 里加一条 {"label":"…","cmd":"…","kind":"…"}，不用改代码。
 */
public class CommandConfig {

    public static class Cmd {
        public String label;
        public String cmd;
        public String kind;    // primary / danger / ghost
        public boolean confirm;
        public String tip;
    }

    public static List<Cmd> load(Context ctx) {
        List<Cmd> out = new ArrayList<>();
        try {
            InputStream in = ctx.getAssets().open("commands.json");
            BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8));
            StringBuilder sb = new StringBuilder();
            String line;
            while ((line = r.readLine()) != null) sb.append(line);
            r.close();
            JSONObject root = new JSONObject(sb.toString());
            JSONArray arr = root.optJSONArray("commands");
            if (arr != null) {
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject o = arr.optJSONObject(i);
                    if (o == null) continue;
                    Cmd c = new Cmd();
                    c.label = o.optString("label", "");
                    c.cmd = o.optString("cmd", "");
                    c.kind = o.optString("kind", "ghost");
                    c.confirm = o.optBoolean("confirm", false);
                    c.tip = o.optString("tip", "");
                    if (!c.label.isEmpty() && !c.cmd.isEmpty()) out.add(c);
                }
            }
        } catch (Exception ignored) {
        }
        if (out.isEmpty()) {
            String[][] f = {
                    {"开插座", "EOPEN", "primary", "0"},
                    {"关插座", "EOFF", "danger", "0"},
                    {"翻转", "ETOG", "ghost", "0"},
                    {"刷新状态", "STATUS", "ghost", "0"},
                    {"进入 WAKE", "WAKE", "ghost", "1"},
                    {"进入 SLEEP", "SLEEP", "danger", "1"},
            };
            for (String[] x : f) {
                Cmd c = new Cmd();
                c.label = x[0]; c.cmd = x[1]; c.kind = x[2];
                c.confirm = "1".equals(x[3]);
                out.add(c);
            }
        }
        return out;
    }
}
