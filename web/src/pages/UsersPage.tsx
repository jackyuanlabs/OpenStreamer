import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { useState, type FormEvent } from 'react';
import type { Role, UserView } from '@openstreamer/shared';
import { api, ApiRequestError } from '../api.ts';
import { useUser } from '../auth.tsx';

export function UsersPage() {
  const me = useUser();
  const qc = useQueryClient();
  const users = useQuery({ queryKey: ['users'], queryFn: api.users });
  const [error, setError] = useState<string | null>(null);

  const update = useMutation({
    mutationFn: ({ id, change }: { id: string; change: Parameters<typeof api.updateUser>[1] }) => api.updateUser(id, change),
    onSuccess: (u) => qc.setQueryData<UserView[]>(['users'], (list) => list?.map((x) => (x.id === u.id ? u : x))),
    onError: (e) => setError(e instanceof ApiRequestError ? e.message : 'request failed'),
  });

  return (
    <>
      <div className="page-head">
        <div>
          <h1>Users</h1>
          <p className="muted">
            Every user sees only their own streams. Media files are read from <code>&lt;media root&gt;/&lt;username&gt;/</code> on
            each worker node.
          </p>
        </div>
      </div>
      <NewUserForm />
      {error && <div className="alert error">{error}</div>}
      <div className="card table-card">
        <table className="table">
          <thead>
            <tr>
              <th>Username</th>
              <th>Role</th>
              <th>Media folder</th>
              <th>Max streams</th>
              <th>Status</th>
              <th />
            </tr>
          </thead>
          <tbody>
            {users.data?.map((u) => (
              <tr key={u.id} className={u.disabled ? 'disabled' : ''}>
                <td>{u.username}</td>
                <td>{u.role}</td>
                <td>
                  <code>{u.mediaDir}/</code>
                </td>
                <td>{u.maxStreams}</td>
                <td>{u.disabled ? 'Disabled' : 'Active'}</td>
                <td className="row-actions">
                  <button
                    className="btn small"
                    onClick={() => {
                      const pw = prompt(`New password for ${u.username} (at least 10 characters):`);
                      if (pw) update.mutate({ id: u.id, change: { password: pw } });
                    }}
                  >
                    Reset password
                  </button>
                  {u.id !== me.id && (
                    <button
                      className="btn small"
                      onClick={() => update.mutate({ id: u.id, change: { disabled: !u.disabled } })}
                    >
                      {u.disabled ? 'Enable' : 'Disable'}
                    </button>
                  )}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>
    </>
  );
}

function NewUserForm() {
  const qc = useQueryClient();
  const [username, setUsername] = useState('');
  const [password, setPassword] = useState('');
  const [role, setRole] = useState<Role>('user');
  const [maxStreams, setMaxStreams] = useState('5');
  const [error, setError] = useState<string | null>(null);

  const create = useMutation({
    mutationFn: () => api.createUser({ username, password, role, maxStreams: Number(maxStreams) }),
    onSuccess: (u) => {
      qc.setQueryData<UserView[]>(['users'], (list) => [...(list ?? []), u]);
      setUsername('');
      setPassword('');
      setError(null);
    },
    onError: (e) =>
      setError(
        e instanceof ApiRequestError
          ? (e.issues?.map((i) => `${i.path}: ${i.message}`).join('; ') ?? e.message)
          : 'request failed',
      ),
  });

  function submit(e: FormEvent) {
    e.preventDefault();
    create.mutate();
  }

  return (
    <form className="card inline-form" onSubmit={submit}>
      <label className="field">
        <span>Username</span>
        <input value={username} onChange={(e) => setUsername(e.target.value)} autoComplete="off" />
      </label>
      <label className="field">
        <span>Password</span>
        <input type="password" value={password} onChange={(e) => setPassword(e.target.value)} autoComplete="new-password" />
      </label>
      <label className="field">
        <span>Role</span>
        <select value={role} onChange={(e) => setRole(e.target.value as Role)}>
          <option value="user">User</option>
          <option value="admin">Administrator</option>
        </select>
      </label>
      <label className="field narrow">
        <span>Max streams</span>
        <input inputMode="numeric" value={maxStreams} onChange={(e) => setMaxStreams(e.target.value.replace(/\D/g, ''))} />
      </label>
      <button className="btn primary" disabled={create.isPending || !username || !password}>
        Create user
      </button>
      {error && <div className="alert error full">{error}</div>}
    </form>
  );
}
