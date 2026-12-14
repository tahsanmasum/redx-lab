/*
  RedX — Firebase config (Cloud Firestore event history only)
  ------------------------------------------------------------------
  Paste the values from Firebase console:
    Project settings (gear icon) > General > Your apps > Web app > Config

  Firebase is used only to keep the event records. There is no Firebase
  sign-in; the dashboard login (admin) stays inside index.html.
  Leave the PASTE_ values as they are and the dashboard still works,
  it just keeps the event log in this browser only.
*/
window.REDX_FIREBASE = {
  apiKey: "AIzaSyBOQP8UD_DajfqX5uA7pXfLRe9QqGI2BR0",
  authDomain: "redx-lab.firebaseapp.com",
  projectId: "redx-lab",
  storageBucket: "redx-lab.firebasestorage.app",
  messagingSenderId: "468875981964",
  appId: "1:468875981964:web:fa074540f429805ac2b7a9"
};
