import { useQueryClient } from '@tanstack/react-query';
import { createContext, useCallback, useContext, useEffect, useState, type ReactNode } from 'react';
import type { UserView } from '@openstreamer/shared';
import { api, ApiRequestError, setCsrfToken, setUnauthorizedHandler } from './api.ts';

interface AuthState {
  user: UserView | null;
  loading: boolean;
  login(username: string, password: string): Promise<void>;
  logout(): Promise<void>;
}

const AuthContext = createContext<AuthState | null>(null);

export function AuthProvider({ children }: { children: ReactNode }) {
  const [user, setUser] = useState<UserView | null>(null);
  const [loading, setLoading] = useState(true);
  const queryClient = useQueryClient();

  const reset = useCallback(() => {
    setUser(null);
    setCsrfToken('');
    queryClient.clear(); // never show one user's data to the next
  }, [queryClient]);

  useEffect(() => {
    setUnauthorizedHandler(reset);
    api
      .me()
      .then((me) => {
        setCsrfToken(me.csrfToken);
        setUser(me.user);
      })
      .catch((e) => {
        if (!(e instanceof ApiRequestError && e.status === 401)) console.error(e);
      })
      .finally(() => setLoading(false));
  }, [reset]);

  const login = useCallback(async (username: string, password: string) => {
    queryClient.clear();
    const me = await api.login(username, password);
    setCsrfToken(me.csrfToken);
    setUser(me.user);
  }, [queryClient]);

  const logout = useCallback(async () => {
    try {
      await api.logout();
    } finally {
      reset();
    }
  }, [reset]);

  return <AuthContext.Provider value={{ user, loading, login, logout }}>{children}</AuthContext.Provider>;
}

export function useAuth(): AuthState {
  const ctx = useContext(AuthContext);
  if (!ctx) throw new Error('useAuth outside AuthProvider');
  return ctx;
}

/** The signed-in user (only use inside authenticated pages). */
export function useUser(): UserView {
  const { user } = useAuth();
  if (!user) throw new Error('not signed in');
  return user;
}
