import { useState } from 'react';
import type { FormEvent } from 'react';
import { call } from '../bridge';
import { Lock, Microsoft, Spinner, User } from '../icons';
import { falconLogo } from '../logo';
import type { LauncherState } from '../types';
import { ErrorCard } from './ErrorCard';

const namePattern = /^[A-Za-z0-9_]{3,16}$/;

export function SignIn({ state }: { state: LauncherState }) {
  const { auth } = state;
  const waiting = auth.status === 'waiting';
  const busy = auth.status === 'working';
  const [name, setName] = useState('');
  const [nameError, setNameError] = useState('');

  const playOffline = (event: FormEvent) => {
    event.preventDefault();
    const player = name.trim();
    if (!namePattern.test(player)) {
      setNameError('Use 3 to 16 letters, numbers or underscores.');
      return;
    }
    setNameError('');
    void call('useOfflineAccount', { name: player }).catch((error: unknown) => {
      setNameError(error instanceof Error ? error.message : 'That name could not be used.');
    });
  };

  return (
    <main className="page centered">
      <div className="auth-stack">
        <section className="card auth-card">
          <img className="auth-logo" src={falconLogo} alt="" width={56} height={56} draggable={false} />
          {waiting ? (
            <>
              <h1>Finish in the Microsoft window</h1>
              <p className="muted">Sign in with the account you play Minecraft with. This page continues by itself.</p>
              <div className="auth-wait">
                <Spinner size={18} /> Waiting for Microsoft…
              </div>
              <button className="btn" onClick={() => void call('cancelSignIn')}>
                Cancel
              </button>
            </>
          ) : (
            <>
              <h1>Choose how to play</h1>
              <p className="muted">
                Sign in with a Microsoft account for your profile, your skin and online servers. Or add an offline account with a local name and play without an account.
              </p>
              <button className="btn microsoft" disabled={busy || !auth.configured} onClick={() => void call('signIn')}>
                {busy ? <Spinner size={18} /> : <Microsoft size={18} />}
                {busy ? auth.message || 'Signing you in…' : 'Sign in with Microsoft'}
              </button>
              {!busy && auth.message && <div className="auth-note">{auth.message}</div>}
              <div className="auth-sep" role="separator">
                <span>or add an offline account</span>
              </div>
              <form className="offline-form" onSubmit={playOffline}>
                <label className="offline-label" htmlFor="offline-name">
                  Offline player name
                </label>
                <div className="offline-row">
                  <input
                    id="offline-name"
                    className="offline-input"
                    value={name}
                    onChange={(event) => {
                      setName(event.target.value);
                      if (nameError) setNameError('');
                    }}
                    placeholder="Steve"
                    maxLength={16}
                    autoComplete="off"
                    spellCheck={false}
                    disabled={busy}
                  />
                  <button className="btn" type="submit" disabled={busy}>
                    {busy ? <Spinner size={18} /> : <User size={18} />} Add offline account
                  </button>
                </div>
                {nameError && <div className="auth-note">{nameError}</div>}
              </form>
              <div className="auth-fine">
                <Lock size={13} /> {state.app.platform === 'windows' ? 'Microsoft sign-in is stored encrypted for your Windows user only.' : 'A Microsoft sign-in is kept in a file that only your user can read.'}
              </div>
              <div className="auth-fine">Offline accounts play singleplayer and offline-mode servers. Online-mode servers need a Microsoft account.</div>
            </>
          )}
        </section>
        {auth.error && <ErrorCard error={auth.error} onRetry={auth.configured ? () => void call('signIn') : undefined} retryLabel="Try again" />}
      </div>
    </main>
  );
}
