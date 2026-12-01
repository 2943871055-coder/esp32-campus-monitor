# Android 原生开发实战手册

> 来源：ESP32 插座控制 App（`android_app`，v1.8）从零到成品的全部踩坑与结论。
> 面向：以后要写原生 Android App（尤其是**无 Gradle 手工构建**、**液态玻璃 / 手势分页**这类重动效界面）的同学。
> 阅读顺序建议：先看第 0、1 节跑通构建，再按需查后面各节的具体问题。

---

## 0. 先决定：要不要 Gradle

| 场景 | 选择 |
|---|---|
| 正常开发、能用 Android Studio、有网络 | **用 Gradle**，别自虐 |
| 离线 / 极简 / 只需要一个能装的小 APK / 想完全掌控产物 | 手工 aapt2 + javac + d8 + apksigner（本手册第 1 节） |

手工构建的好处是产物结构完全透明、构建秒级；代价是所有 AGP 帮你做的事（资源合并、库 R 类重写、manifest 合并、native 库处理）都要自己做一遍。

---

## 1. 手工构建链（无 Gradle）

### 1.1 需要的东西

- JDK 17（便携版即可，不用装系统级）
- Android SDK：`platforms/android-36/android.jar` + `build-tools/36.0.0/`（含 aapt2、d8、zipalign、apksigner）

### 1.2 四步流水线

```powershell
# 1) 编译资源
aapt2 compile --dir res -o build\res.zip

# 2) 链接：生成 base.apk + R.java
aapt2 link -o build\base.apk -I $androidJar `
    --manifest AndroidManifest.xml `
    -R build\res.zip --java build\gen -A assets --auto-add-overlay

# 3) 编译 Java + 打包 dex
javac -encoding UTF-8 -source 8 -target 8 -bootclasspath $androidJar `
      -classpath "$androidJar;<libs/*.jar>" -d build\classes @build\javac.args
jar cf build\classes.jar -C build\classes .
d8 --release --lib $androidJar --min-api 33 --output build\dex build\classes.jar

# 4) 塞进 apk、对齐、签名
zipalign -p -f 4 build\unsigned.apk build\aligned.apk
apksigner sign --ks keystore\app.keystore --ks-key-alias app `
         --ks-pass pass:xxx --key-pass pass:xxx -out App.apk build\aligned.apk
```

关键注意点：

- **keystore 必须放在源码目录（如 `keystore/`），不要放在 `build/`**。构建脚本第一件事通常是清空 `build/`，签名会每次重生成 → 新包和旧包签名不一致 → 覆盖安装失败（`INSTALL_FAILED_UPDATE_INCOMPATIBLE`）。
- **第三方 jar 不要交给 d8 多输入**：先 `jar xf` 解包，合并进自己的 `classes.jar` 再统一交给 d8（脚本第 1 节里的 `libclasses` 做法）。d8 的路径转义在 PowerShell 下很容易出问题。
- **PowerShell 脚本含中文注释时必须存成 UTF-8 with BOM**。PS 5.1 按 ANSI 解析无 BOM 的 UTF-8，一行中文注释就能把整个脚本语法搞崩，报错还指向莫名其妙的行号。

---

## 2. 第三方库集成（最容易卡住的环节）

### 2.1 Kotlin 写的库（AAR）

Android 上大量现成 UI 库是 Kotlin。手工构建要额外做三件事：

1. **必须把 `kotlin-stdlib` 打进 APK**（否则 `NoClassDefFoundError: kotlin.jvm.internal.Intrinsics`）。从 Maven Central 下 `kotlin-stdlib-x.y.z.jar`，按上面第 1.2 节合并进 classes.jar。
2. **AAR 里的 `classes.jar`** 同样解包合并。
3. **AAR 里的资源**（`res/`）要单独 `aapt2 compile` 后作为第二个 `-R` 参与 `link`。

### 2.2 库的自有 R 类（AGP 会自动处理，手工必须自己补）

库的字节码里引用的是**库自己包名下的 R**（例如 `com.example.liquidglass.R.styleable.LiquidGlassView`）。手工构建只给 app 生成 R，运行到库解析 XML 属性时就会 `NoClassDefFoundError`。

解决办法：**用完全相同的输入再 link 一次，把 R.java 生成到库的包名下**，一起编译进 APK：

```powershell
aapt2 link -o build\lib_dummy.apk -I $androidJar `
    --manifest AndroidManifest.xml `
    -R build\res.zip -R build\libres.zip --auto-add-overlay `
    --java build\gen_lib --custom-package com.example.liquidglass
# 然后把 build\gen_lib\com\example\liquidglass\R.java 拷进 javac 的源文件列表
```

两次 link 的输入完全一致 ⇒ 资源 ID 一致 ⇒ 库运行期读到的 attr ID 和最终资源表完全对应。这是手工构建接 AAR 的通用套路，换成任何库只要改 `--custom-package`。

### 2.3 native 库（.so）

- 压缩放入 `lib/arm64-v8a/*.so`。
- **`android:extractNativeLibs` 保持默认（true）**。设成 `false` 时系统要求 .so 按 16KB 页对齐，手工 zipalign 很容易满足不了，安装直接报 `INSTALL_FAILED_INVALID_APK: Failed to extract native libraries, res=-2`。
- 只放真机需要的 ABI（本项目只放 arm64-v8a），APK 能小一半。

---

## 3. 液态玻璃（iOS 26 那套）

### 3.1 选型：别自己写

| 你的界面 | 用哪个 |
|---|---|
| Compose | `Kyant0/AndroidLiquidGlass` |
| **传统 View / XML** | **`QWEA0/Liquid-Glass-Android`**（本次采用） |
| 只要磨砂、不要折射 | `Dimezis/BlurView` 4.x |

`QWEA0/Liquid-Glass-Android` 是 `FrameLayout` 子类，API 33+ 走单 pass AGSL（SDF 折射 + 色散 + 重力高光），低版本降级 C++/NEON 模糊。MIT，可商用。

### 3.2 五个必知参数陷阱（全部实测踩过）

| 现象 | 真实原因 | 正确做法 |
|---|---|---|
| 玻璃**像图片糊在组件上**，移动时不跟着变 | 库里默认 `enableDynamicBackground=false`，背景只采样一次 | 所有玻璃设 `true` |
| 亮壁纸下**整体发灰、发暗** | `GlassMaterial.CLEAR` 的枚举里写死 `dimAmount=0.16`（没有开关） | 用 `REGULAR` + `setEnableAdaptiveTint(false)` + `setBlurAmount(0.03~0.045)` |
| 小控件（按钮、水滴）**光学上隐形** | `adaptiveLensScale` 会按短边把 <110dp 的形状参数压到极小 | `setAdaptiveLensScale(false)`，手动给 `bevelWidth/refractionHeight` |
| 按压放大时**被切成方框** | 祖先容器 `clipChildren` / `clipToPadding` 裁剪 | 整条祖先链 `setClipChildren(false)` + `setClipToPadding(false)` |
| 动画中玻璃**折射内容冻结** | 硬件加速下 `translationX/alpha` 动画**不会重执行**子视图的 `draw()`，采样坐标不变 | 见 3.3 |

### 3.3 玻璃必须"逐帧踢一下"

这是整套方案的核心认知：

> **容器平移、滚动、缩放、alpha 动画都不会重新录制子视图的显示列表**，所以玻璃内部按屏幕坐标采样壁纸的结果会冻结。必须主动 `invalidate()` 玻璃视图。

所有需要处理的位置：

- 手势拖动 / 翻页动画的每帧（`applyOffset()` 里）
- `ScrollView.setOnScrollChangeListener` 每次回调
- 浮层张合动画（`animate().setUpdateListener`）
- 底栏水滴跟随平移

玻璃里再嵌玻璃（卡片里放玻璃按钮）时，重绘要**递归整棵子树**，不能只看一层。

### 3.4 玻璃采样源

`glass.setBackdropSource(壁纸ImageView)` 一次设定，所有玻璃统一读它。比依赖"直接父容器"可控得多，且保留 GPU 管线。

---

## 4. 手势分页：不抽搐的连续位移模型

"抽搐"几乎都来自**两套动画同时写位置**，或者**动画取消后错误落位**。本项目最终方案：

### 4.1 单一状态 + 统一渲染

```java
float pageOffset;               // 0..2 小数，唯一的位置真相
void applyOffset(float off) {   // 三页一起平移，无分段动画
    for (i in 0..2) {
        ScrollView p = pages[i];
        float dx = (i - off) * width;
        越远则 GONE；否则 translationX = dx；alpha = 1 - |dx|/w * 0.25
        卡片按序号 0.92~1.06 错峰平移 → 视差立体感（落位自然归零，无需二次动画）
        逐帧 invalidate 玻璃
    }
}
```

点击 tab、手势松手、手势拖动**全部**走这一个函数；区别只是谁在改变 `pageOffset`（ValueAnimator 或手指）。

### 4.2 三条防抽搐铁律

1. **握停动画必须先移除监听器再 cancel**：`Animator.cancel()` **也会**触发 `onAnimationEnd`，不处理就会"假装已落位"，页面上出现瞬移。
   ```java
   anim.removeAllListeners(); anim.cancel(); anim = null;
   ```
2. **落位回调里校验来源**：`if (a != pageAnim) return;`，防止已被新动画/手势接管的旧动画回调乱落位。
3. **手指接管时立刻停动画**：手势 `onGrab()` 时 `stopPageAnim()`（不落位），从当前位置无缝转跟手。绝不能让动画和手指同时写 `translationX`。

### 4.3 插值器

- 位移类：`PathInterpolator(0.22, 1, 0.36, 1)`（EASE_OUT），**不要用带过冲的弹簧**，回弹看起来就是抽搐。
- 需要弹性（如按压回缩）：只给缩放用 `SPRING = (0.34, 1.35, 0.64, 1)`。

### 4.4 跟手底栏（玻璃水滴）

- 选中指示做成真正的玻璃视图叠在栏上，`followProgress(pageOffset)` 逐帧贴位置。
- 容器 `onInterceptTouchEvent` 恒 `true`，所有触摸自己处理，避免子视图抢事件导致"拖不动"。
- 拖动阈值取 `cell * 0.12`，松手按 `Math.round(pillPos)` 吸附。

### 4.5 动态模糊（要克制）

- 用 `RenderEffect.createBlurEffect` **预建 4 档**，按 |Δoffset| 选档，**只在跨档时 set**；每帧新建对象必然掉帧。
- **只糊壁纸等于没糊**（背景本来就软）。要糊"壁纸 + 可见页面"才有运动感。
- 落位必须清零（`setRenderEffect(null)`），否则卡在中间档位上，整个界面长期"白内障"。
- 把开关和强度做成设置项，别替用户拍板（本项目最终默认"微弱 2.5dp"）。

---

## 5. 明暗自适应配色（黑白字随背景）

### 5.1 全局 vs 局部

- **全局主题**（`Look.computeFrom(壁纸)`）只适合"整体黑白倾向"，不能解决同一屏里亮区/暗区并存。
- **局部**才是正解：预先按 10×20 网格统计壁纸亮度，`regionLuminance(x, y, w, h)` 按屏幕坐标取局部均值，`> 0.58` 用深色字。

### 5.2 两个必须的工程细节

1. **模式守卫**：`WeakHashMap<View, Boolean>` 记住上次的黑/白，没翻转就直接 return。每次 `setTextColor` 都会触发整页重新排版，是抖动的隐性来源。
2. **自绘控件要在 `onDraw` 里逐格测**：底栏这种一格一格的控件，整条测平均值会被深色区域带偏（本项目就出现过"三个字全黑、压在黑色蛙脚上看不清"）。每格单独测 + 反色 `setShadowLayer` 光晕兜底混合背景。
3. 语义色（红/绿/蓝）不能简单翻黑白——保留**色相与透明度**，只把明度推到背景另一端（HSV 调 V）。

---

## 6. 绘制与 View 体系八大陷阱

1. **硬件加速动画不重录显示列表** → 见 3.3。任何"按屏幕坐标采样背景"的自绘组件都会冻结。
2. **`ViewGroup.addView(child, lp)` 内部会虚分派到被重写的三参 `addView`**。子类重写 `addView` 做转发时，构造器里必须调 `super.addView(child, -1, lp)`，否则 child 被塞进自己形成环 → 布局时 `StackOverflowError`（堆栈全是 `resetResolvedLayoutDirection`）。
3. **`Animator.cancel()` 会触发 `onAnimationEnd`** → 假落位。
4. **`GradientDrawable` 没有固有尺寸**：给 `Switch.setThumbDrawable()` 用之前必须 `setSize(w,h)`，否则 thumb 被缩成 0，"开关圆圈凭空消失"。
5. **方法名坑**：`Switch` 上是 `setThumbDrawable`，不是 `setThumb`。
6. **纯图标按钮的居中**：不要套一层 `LinearLayout`，图标直接 `addView` 到容器 + `FrameLayout.LayoutParams(gravity=CENTER)` + 横竖 padding 对称，否则图标会有一个固定的偏心偏移。
7. **`elevation` 阴影需要 outline**：`setOutlineProvider`（圆角矩形）+ `setElevation`，比自绘阴影便宜得多。
8. **预模糊位图贴片 ≠ 实时玻璃**：把壁纸预先模糊成 bitmap 贴到每个组件上，在**动画期间**看起来极假（这就是"图片糊在组件上"的观感）。要真玻璃就得实时采样。

---

## 7. 网络通道：双通道 + 自动回落

本项目实测有效的一套（校园网环境尤其有用）：

- **主通道 MQTT**（`broker.emqx.io`），**回落 ntfy.sh:443**。
- 设备状态 JSON 里带 `"ch":"MQTT|NTFY"`，App 据此决定这条指令走哪条通道。**只做"优先"不做"选路"会丢消息。**
- 校园网常见：DNS 解析正常但 1883/8883 TCP 不通（`rc=-2`），所以要能无声降级。
- **Paho 在手工构建的 APK 里容易资源缺失**（`MissingResourceException`）。写个几百行的最小 MQTT 客户端（CONNECT/SUBSCRIBE QoS1/PUBLISH/PINGREQ + 退避重连）比调 Paho 快。
- 指令做 **1 秒挂起 + 可被新指令顶掉**：误触不浪费额度，也不会真的来回切插座。

---

## 8. 调试手段（ADB 实操）

```powershell
adb devices
adb install -r --no-incremental App.apk     # 手工包建议禁用增量安装
adb shell am force-stop com.x.y             # 先杀掉，避免"重复启动"看不到新代码
adb logcat -c                               # 清日志
adb shell am start -n com.x.y/.MainActivity
adb logcat -d | findstr /C:"FATAL EXCEPTION"
```

截图正确姿势（**别用 PowerShell 重定向**，会把二进制写坏）：

```powershell
adb shell screencap -p /sdcard/s.png
adb pull /sdcard/s.png $env:TEMP\s.png
adb shell rm /sdcard/s.png
```

踩过的坑：

- **国产 ROM 安装弹确认框**：`INSTALL_FAILED_ABORTED: User rejected permissions` 就是没人点"允许"。要么手机上点一下，要么直接把 APK 拷到桌面手动装。
- **抓动画中途帧不可靠**：`adb shell input swipe` 放在后台 Job 里，执行时刻和截图时刻对不上，抓到的往往还是静止帧。判断动画效果优先靠真机手感/录屏，别依赖中途截图下结论。
- **`dumpsys package <pkg> | findstr versionName`** 是确认"到底装上没有、是不是新版本"的最快方式（安装命令返回 Success 不等于你看到的就是新包）。

---

## 9. 交付前检查清单

- [ ] 冷启动无 `FATAL EXCEPTION`（`logcat -c` 后全新启动看一遍）
- [ ] 每个开关来回切一遍，不崩溃、状态能持久化
- [ ] 换页 / 滚动 / 上滑浮层 / 返回键，各走三遍（翻页连点做压力测试）
- [ ] 深色壁纸 + 亮色壁纸两种极端下，文字都可读（这是自适应配色的照妖镜）
- [ ] 玻璃/动效在**亮色高明度壁纸**上不发灰（本项目的"奶蛙"壁纸就是标准测试图）
- [ ] 与旧版本签名一致（能覆盖安装，不丢数据）
- [ ] 关掉系统动画（开发者选项"动画时长 0"）后界面仍然可用
- [ ] APK 同时交付到桌面，别只在 build 目录

---

## 10. 参数速查（本项目最终值）

| 项 | 值 | 位置 |
|---|---|---|
| 卡片玻璃 | REGULAR, blur 0.035, bevel 26dp, refraction 44dp, dispersion 0.08 | `GlassCard` |
| 顶栏 / 底栏 | 同上，blur 0.045 | `MainActivity.buildRoot` |
| 玻璃按钮 | 18dp 圆角, bevel 14dp, refraction 20dp, pressScale 1.045 | `Ui.glassButton` |
| 底栏水滴 | bevel 16dp, refraction 28dp, adaptiveLensScale=false, 白染 0.14 | `TabBarView` |
| 雾度三档 | 0.012 / 0.035 / 0.07 | `GlassKit.setFrostDensity` |
| 翻页模糊三档 | 2.5 / 5 / 9 dp | `MainActivity.blurMaxDp` |
| 翻页时长 / 插值 | 380ms / EASE_OUT | `animateOffsetTo` |
| 局部亮度阈值 | 0.58 | `applyLocalTone` / `TabBarView` |

---

## 11. 一句话总结

**能用成熟库就别自己写**（液态玻璃、模糊都有人做好了）；
**能用单一状态就别用多套动画**（抽搐 90% 来自状态分裂）；
**凡是"按屏幕坐标采样背景"的东西，动画中都要逐帧踢它**（这是整个液态玻璃观感的命门）。
