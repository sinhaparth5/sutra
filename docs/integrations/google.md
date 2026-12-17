# Connect with Google

Google credentials use one OAuth client per sutra instance. You create that client once in Google Cloud Console. After that, each Google account is a single **Connect with Google** button.

There's no shared client built in. Google has to verify any client that asks for scopes like `gmail.send`, and an open-source binary can't keep a client secret private. So each instance brings its own.

## 1. Create the OAuth client (once)

Settings → **Google** links to each of these steps in the console:

1. [Create a project](https://console.cloud.google.com/projectcreate).
2. Enable the APIs you'll use:
   - [Gmail](https://console.cloud.google.com/apis/library/gmail.googleapis.com)
   - [Sheets](https://console.cloud.google.com/apis/library/sheets.googleapis.com)
   - [Drive](https://console.cloud.google.com/apis/library/drive.googleapis.com)
   - [Calendar](https://console.cloud.google.com/apis/library/calendar-json.googleapis.com)
3. [Set up the consent screen](https://console.cloud.google.com/auth/overview):
   - Choose **External**.
   - Add your own address as a test user.
   - While the app is in *Testing*, Google expires refresh tokens after 7 days. Publish the app to keep tokens longer. An unverified app shows a warning screen, but it works for your own account.
4. [Create an OAuth client](https://console.cloud.google.com/auth/clients/create):
   - Type: **Web application**.
   - Authorized redirect URI: the one Settings shows, `<origin>/oauth2/callback`. For a local instance that's `http://localhost:8080/oauth2/callback`. Google accepts plain `http` only for `localhost`; any other host needs `https`.
5. Paste the **Client ID** and **Client secret** into Settings → Google and save.

The client is stored as a `googleApp` credential, encrypted in the vault like every other secret.

## 2. Connect an account

Go to Credentials → New credential, choose type `google`, tick the services, and click **Connect with Google**. A popup opens Google's account picker. When it closes, the credential shows the connected address.

| Service | Scope |
|---|---|
| Gmail: send | `https://www.googleapis.com/auth/gmail.send` |
| Gmail: read | `https://www.googleapis.com/auth/gmail.readonly` |
| Sheets | `https://www.googleapis.com/auth/spreadsheets` |
| Drive files | `https://www.googleapis.com/auth/drive.file` |
| Calendar events | `https://www.googleapis.com/auth/calendar.events` |

To add a service later, edit the credential, tick it and click **Reconnect**. sutra asks with `include_granted_scopes=true`, so the scopes you granted before are kept.

Tokens refresh automatically, the same way as for `oauth2` credentials. A `google` credential works wherever an `oauth2` one does: the HTTP Request node (auth type *credential*), Send Email, and the password-reset sender (Settings → Email → Google account).

## Disconnect

Deleting a `google` credential first revokes its token at Google, then removes it.

To change the client, edit Settings → Google. Refresh tokens belong to the client that issued them, so after a change, reconnect each Google credential.
