/*
  RedX — Firebase web config
  ------------------------------------------------------------------
  Paste the values from Firebase console:
    Project settings (gear icon) > General > Your apps > Web app > SDK setup and configuration > Config

  These values are NOT secret. Every Firebase web app ships them to the browser.
  What keeps your data private is firestore.rules (each account can only read
  and write its own users/{uid} document) and the device key, which never
  leaves the browser.
*/
window.REDX_FIREBASE = {
  apiKey: "PASTE_YOUR_API_KEY",
  authDomain: "PASTE_YOUR_PROJECT_ID.firebaseapp.com",
  projectId: "PASTE_YOUR_PROJECT_ID",
  storageBucket: "PASTE_YOUR_PROJECT_ID.firebasestorage.app",
  messagingSenderId: "PASTE_YOUR_SENDER_ID",
  appId: "PASTE_YOUR_APP_ID"
};

/* First-login default only. After that the device ID is saved in your account
   and can be changed in Dashboard > Settings. Must match RGS_DEVICE_ID in the
   ESP32's secrets.h. */
window.REDX_DEFAULTS = {
  deviceId: "rgs-lab-dz11v4"
};
