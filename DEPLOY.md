# Deploy RedX — step by step

You will do this once, in this order:

| Part | Where | Time |
|---|---|---|
| 1 | ESP32: set your keys and upload | 10 min |
| 2 | Firebase: project, sign-in, database, rules | 15 min |
| 3 | GitHub: push the repo | 5 min |
| 4 | Vercel: import and deploy | 5 min |
| 5 | Firebase: allow your Vercel domain | 2 min |
| 6 | First sign-in and checks | 5 min |

---

## Part 1 — ESP32

1. Open `firmware/ESP32/` on your computer.
2. Copy `secrets.example.h` and rename the copy to **`secrets.h`** (same folder).
3. Edit `secrets.h`:
   ```c
   #define RGS_DEVICE_ID   "redx-lab-7q4m2k"        // your own, hard to guess
   #define RGS_DEVICE_KEY  "a-long-private-key-123"  // 12+ characters, you will type this on the dashboard
   #define RGS_AP_PASS     "my-hotspot-pass"         // 8+ characters
   ```
   Write the device ID and device key down. `secrets.h` is in `.gitignore`, so it never goes to GitHub.
4. Open `firmware/ESP32/ESP32.ino` in Arduino IDE. Board **ESP32 Dev Module**, upload speed **115200** if uploads fail.
5. Upload. Open **Serial Monitor at 115200**. After the first minute you should see a block every 2 s that ends with a `Network :` line.
6. First boot has no Wi-Fi: join the hotspot **Robotics Lab Safety System** (your `RGS_AP_PASS`), open **192.168.4.1**, pick your Wi-Fi.
7. Wait for `Network : Wi-Fi ... MQTT connected`.

> If you see `MQTT NOT connected (rc -2)`, your network blocks MQTT port 1883. Try a phone hotspot.

---

## Part 2 — Firebase

### 2.1 Create the project
1. Go to **console.firebase.google.com** → **Create a project** (or **Add project**).
2. Name it, e.g. `redx-lab`. Google Analytics is not needed — turn it off.
3. Wait until the project is ready → **Continue**.

### 2.2 Register the web app and copy the config
1. On the project home, click the **Web** icon `</>` (**Add app → Web**).
2. Nickname: `redx-web`. **Do not** tick Firebase Hosting (Vercel hosts the site).
3. Click **Register app**. You will see a `firebaseConfig = { ... }` block.
4. Open `firebase-config.js` in this repo and paste each value:
   ```js
   window.REDX_FIREBASE = {
     apiKey: "AIza....",
     authDomain: "redx-lab.firebaseapp.com",
     projectId: "redx-lab",
     storageBucket: "redx-lab.firebasestorage.app",
     messagingSenderId: "1234567890",
     appId: "1:1234567890:web:abc123"
   };
   window.REDX_DEFAULTS = { deviceId: "redx-lab-7q4m2k" };   // = RGS_DEVICE_ID from Part 1
   ```
   These values are safe to commit — they only say *which* project to talk to. The rules in 2.4 decide who can read what.

> Lost the config later? **Project settings** (gear icon) → **General** → **Your apps** → **SDK setup and configuration** → **Config**.

### 2.3 Turn on sign-in and create your account
1. Left menu **Build → Authentication** → **Get started**.
2. **Sign-in method** tab → **Email/Password** → **Enable** → **Save**. (Leave "Email link" off.)
3. **Users** tab → **Add user** → your email + a strong password → **Add user**.
   Add one user per lab admin. Every account gets its own private settings and history.
4. *(Optional, recommended)* If your console shows **Settings → User actions**, untick **Enable create (sign-up)**, so only accounts you add can exist. Even without this, the rules keep every account sealed to its own data.

### 2.4 Create the database and publish the rules
1. **Build → Firestore Database** → **Create database**.
2. If it asks for an edition, choose **Standard**.
3. Location: pick one near you, e.g. **asia-south1 (Mumbai)** or **asia-southeast1 (Singapore)**. This cannot be changed later.
4. Choose **Start in production mode** → **Create**.
5. Open the **Rules** tab, delete everything, paste the whole content of **`firestore.rules`** from this repo → **Publish**.

You do not need to create any collections; the app creates `users/{your uid}` on first sign-in.

<details>
<summary>Alternative: publish the rules from the terminal</summary>

```bash
npm install -g firebase-tools
firebase login
firebase use --add            # pick your project, alias "default"
firebase deploy --only firestore:rules
```
</details>

---

## Part 3 — GitHub

1. Create a new repository on GitHub (private or public — no secrets are inside either way).
2. Upload the repo **so that `index.html` sits at the top level**, not inside a folder:
   ```bash
   cd redx
   git init
   git add .
   git commit -m "RedX lab safety system"
   git branch -M main
   git remote add origin https://github.com/<you>/redx.git
   git push -u origin main
   ```
   Or drag the folder contents into GitHub's **Add file → Upload files** page.
3. Check on GitHub that **`firmware/ESP32/secrets.h` is NOT there**. Only `secrets.example.h` should be.

---

## Part 4 — Vercel

1. **vercel.com** → **Add New… → Project** → **Import** your GitHub repo.
2. **Framework Preset: Other**. Leave **Build Command** and **Output Directory** empty. Root Directory: `./`.
3. **Deploy**. You get a URL like `https://redx-lab.vercel.app`.

Every `git push` to `main` redeploys automatically. `.vercelignore` keeps the firmware, docs and rules off the public site — only the web app is served.

---

## Part 5 — Allow your Vercel domain in Firebase

Firebase only signs people in from domains you approve.

1. Firebase console → **Authentication → Settings → Authorized domains** → **Add domain**.
2. Add your Vercel domain **without** `https://`, e.g. `redx-lab.vercel.app`.
3. Add your custom domain too if you connect one later.

> Skipping this gives: *"This website is not in Firebase Authentication > Settings > Authorized domains."*

---

## Part 6 — First sign-in

1. Open your Vercel URL → **Open dashboard**.
2. Enter your **email**, **password** (from 2.3) and the **device key** (`RGS_DEVICE_KEY` from Part 1).
   Tick **Remember the device key on this browser** only on your own computer.
3. Go to **Settings** and check **Device ID** = your `RGS_DEVICE_ID`. Name your 5 flame zones. **Save settings** — this saves to your account, so every browser you sign in from gets them.
4. The status chips should show **Broker** and **Device** green within a few seconds.
5. **Settings → Cloud history** should say *Synced*. Trigger a test (flame for 3 s) — the event appears in **Events** and survives a page reload or a different browser.

### Checklist

- [ ] Serial Monitor: `MQTT connected -> dashboard is receiving`
- [ ] Dashboard: Broker green, Device green, readings moving
- [ ] Settings: Device ID matches, zones named, Cloud history *Synced*
- [ ] Events: a test event is still there after reload
- [ ] Firestore console → `users/<uid>/events/...` shows only `t, v, iv, d, at` (ciphertext, no readable text)

---

## Troubleshooting

| You see | Fix |
|---|---|
| *Firebase is not set up yet* | `firebase-config.js` still has `PASTE_...` values — Part 2.2, then push again |
| *Wrong email or password* | Check the user exists in Authentication → Users |
| *Email/Password sign-in is not enabled* | Part 2.3 step 2 |
| *...not in Authorized domains* | Part 5 |
| *Firestore refused access. Publish firestore.rules* | Part 2.4 step 5 — the rules were not published |
| *Wrong device key* | Must equal `RGS_DEVICE_KEY` in `secrets.h` exactly (case-sensitive) |
| Signed in but readings never arrive | Device ID in Settings ≠ `RGS_DEVICE_ID`, or Demo data is on, or the ESP32 shows `MQTT NOT connected` |
| Device chip says *Can't decrypt* | Device key or device ID differs between the browser and `secrets.h` |
| Old version after a push | Hard refresh (Ctrl+Shift+R). `firebase-config.js` is served with `no-cache` |

---

## Good to know

- **History is written by the browser.** The ESP32 talks only to the broker; an open dashboard tab decrypts each event and saves an encrypted copy to Firestore. Events that happen while no dashboard is open still trigger the siren and fan, but are not added to the cloud history.
- **Changing the device key** = change `RGS_DEVICE_KEY`, upload, then sign in with the new key. Older history encrypted with the previous key stays hidden (it cannot be read without the old key).
- **Firebase cost:** one lab stays well inside the free Spark plan (a few hundred small writes a day).
- **Sign out** removes the device key from that browser and signs you out of Firebase.
