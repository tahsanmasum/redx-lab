# Deploy RedX — step by step

You will do this once, in this order:

| Part | Where | Time |
|---|---|---|
| 1 | ESP32: upload the firmware | 10 min |
| 2 | Firebase: project + Firestore database for the event history | 10 min |
| 3 | GitHub: push the repo | 5 min |
| 4 | Vercel: import and deploy | 5 min |
| 5 | Open the dashboard and check | 5 min |

Firebase is used **only** to keep the event records. There are no Firebase accounts or sign-in — the dashboard keeps its own admin login.

---

## Part 1 — ESP32

1. Open `firmware/ESP32/ESP32.ino` in Arduino IDE. Board **ESP32 Dev Module** (upload speed 115200 if uploads fail).
2. At the top of the file you can see:
   ```c
   static const char* DEVICE_ID      = "rgs-lab-dz11v4";   // same as Device ID on the dashboard
   static const char* ADMIN_PASSWORD = "12345678";          // same as the dashboard login password
   static const char* AP_PASS        = "12345678";          // setup hotspot password
   ```
   Leave them as they are for the first test (see *Change the password* below before real use).
3. Upload. Open **Serial Monitor at 115200**. After the first minute a status block prints every 2 s, ending with a `Network :` line.
4. First boot has no Wi-Fi: join the hotspot **Robotics Lab Safety System** (password `12345678`), open **192.168.4.1**, pick your Wi-Fi.
5. Wait for `Network : Wi-Fi ... MQTT connected`.

> `MQTT NOT connected (rc -2)` means the network blocks MQTT port 1883. Try a phone hotspot.

---

## Part 2 — Firebase (event history)

### 2.1 Create the project
1. Go to **console.firebase.google.com** → **Create a project**.
2. Name it, e.g. `redx-lab`. Turn Google Analytics off (not needed) → **Create project** → **Continue**.

### 2.2 Create the database
1. Left menu **Build → Firestore Database** → **Create database**.
2. If it asks for an edition, choose **Standard**.
3. Location: one near you, e.g. **asia-south1 (Mumbai)** or **asia-southeast1 (Singapore)**. This cannot be changed later.
4. Choose **Start in production mode** → **Create**.

### 2.3 Publish the rules
1. In Firestore, open the **Rules** tab.
2. Delete everything, paste the whole content of **`firestore.rules`** from this repo → **Publish**.

These rules let the dashboard **add** event records under `devices/<device-id>/events` and read them back. Nobody can edit or delete records from the website. Nothing else in the database is reachable.

### 2.4 Copy the web config
1. Project home → click the **Web** icon `</>` (**Add app → Web**).
2. Nickname `redx-web`. **Do not** tick Firebase Hosting (Vercel hosts the site) → **Register app**.
3. Copy the values from the `firebaseConfig = { ... }` block into **`firebase-config.js`**:
   ```js
   window.REDX_FIREBASE = {
     apiKey: "AIza....",
     authDomain: "redx-lab.firebaseapp.com",
     projectId: "redx-lab",
     storageBucket: "redx-lab.firebasestorage.app",
     messagingSenderId: "1234567890",
     appId: "1:1234567890:web:abc123"
   };
   ```
   These values are not secret — they only say which project to use. The rules decide what is allowed.

No Authentication setup is needed. You do not need to create any collection; the first event creates it.

> Lost the config? **Project settings** (gear icon) → **General** → **Your apps** → **Config**.

---

## Part 3 — GitHub

1. Create a new GitHub repository.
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

> If the repository is **public**, the default password is visible to everyone (it is in `ESP32.ino`). Make the repository private, or change the password first.

---

## Part 4 — Vercel

1. **vercel.com** → **Add New… → Project** → **Import** your GitHub repo.
2. **Framework Preset: Other**. Leave **Build Command** and **Output Directory** empty. Root Directory `./`.
3. **Deploy**. You get a URL like `https://redx-lab.vercel.app`.

Every `git push` to `main` redeploys automatically. `.vercelignore` keeps the firmware, docs and rules off the public site.

---

## Part 5 — Open the dashboard

1. Open your Vercel URL → **Open dashboard**.
2. Sign in: username **admin**, password **12345678**.
3. **Settings → Device ID** must be `rgs-lab-dz11v4` (same as `DEVICE_ID` in `ESP32.ino`). **Demo data** must be **off**.
4. **Settings → Cloud history** should say *Connected*.
5. Trigger a test (hold a flame in front of the sensor for 3 s). The event appears in **Events**. Reload the page or open it on another computer — the event is still there.
6. In the Firebase console → **Firestore Database → Data** you will see `devices / rgs-lab-dz11v4 / events / ...`. Each record holds `t` (time), `iv`, `d` (encrypted event) and `at`. The readable version is the dashboard's **Events** tab.

### Checklist
- [ ] Serial Monitor: `MQTT connected -> dashboard is receiving`
- [ ] Dashboard: Broker green, Device green, readings moving
- [ ] Settings → Cloud history: *Connected*
- [ ] A test event survives a page reload
- [ ] Firestore console shows the record under `devices/<device-id>/events`

---

## Change the password (before real use)

The password is used for the dashboard login **and** to encrypt everything, so it must be changed in two places.

1. **ESP32:** in `ESP32.ino` set `ADMIN_PASSWORD = "your-new-password";` and upload.
2. **Website:** the dashboard stores only a hash of `admin:<password>`. Make the new hash:
   - Mac / Linux: `echo -n "admin:your-new-password" | shasum -a 256`
   - Windows PowerShell: `[BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes("admin:your-new-password"))).Replace("-","").ToLower()`

   In `index.html` search for `LOGIN_HASH` and replace the long value with your new hash. Push to GitHub.
3. Sign in with the new password. Events saved under the old password stay in Firebase but are hidden (they can only be read with the old password).

---

## Troubleshooting

| You see | Fix |
|---|---|
| Cloud history: *Not set up* | `firebase-config.js` still has `PASTE_...` values — Part 2.4, then push again |
| Cloud history: *Firestore refused the request* | Rules not published — Part 2.3 |
| Cloud history: *Loading history failed* | Firestore database not created (Part 2.2), or a typo in `projectId` |
| Signed in but readings never arrive | Device ID differs from `ESP32.ino`, Demo data is on, or the ESP32 shows `MQTT NOT connected` |
| Device chip says *Can't decrypt* | Password or device ID differs between the website and `ESP32.ino` |
| Old version after a push | Hard refresh (Ctrl+Shift+R) |

---

## Good to know

- **History is written by the dashboard.** The ESP32 talks only to the MQTT broker. An open dashboard tab saves each event to Firestore. Events that happen while no dashboard is open still sound the siren, but are not added to the cloud history.
- **Clear log** on the Events page clears only that browser. To delete records from Firebase, use the Firebase console.
- **Cost:** one lab stays well inside Firebase's free Spark plan.
