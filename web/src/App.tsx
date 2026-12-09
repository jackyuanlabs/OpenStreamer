import { useState } from 'react';
import { useAuth, useUser } from './auth.tsx';
import { useEventStream } from './events.ts';
import { LoginPage } from './pages/LoginPage.tsx';
import { StreamsPage } from './pages/StreamsPage.tsx';
import { UsersPage } from './pages/UsersPage.tsx';

type Page = 'streams' | 'users';

export function App() {
  const { user, loading } = useAuth();
  if (loading) return <div className="splash">Loading…</div>;
  if (!user) return <LoginPage />;
  return <Shell key={user.id} />;
}

function Shell() {
  const user = useUser();
  const { logout } = useAuth();
  const connection = useEventStream();
  const [page, setPage] = useState<Page>('streams');

  return (
    <div className="shell">
      <header className="topbar">
        <div className="brand">
          <img src="/favicon.svg" alt="" width={22} height={22} />
          OpenStreamer
        </div>
        <nav>
          <button className={page === 'streams' ? 'tab active' : 'tab'} onClick={() => setPage('streams')}>
            My streams
          </button>
          {user.role === 'admin' && (
            <button className={page === 'users' ? 'tab active' : 'tab'} onClick={() => setPage('users')}>
              Users
            </button>
          )}
        </nav>
        <div className="topbar-right">
          <span className={`conn conn-${connection}`} title="Live updates">
            {connection === 'live' ? 'Live' : connection === 'connecting' ? 'Connecting…' : 'Reconnecting…'}
          </span>
          <span className="whoami">
            {user.username}
            {user.role === 'admin' && <span className="pill">admin</span>}
          </span>
          <button className="btn ghost" onClick={() => void logout()}>
            Sign out
          </button>
        </div>
      </header>
      <main className="content">{page === 'streams' ? <StreamsPage /> : <UsersPage />}</main>
    </div>
  );
}
