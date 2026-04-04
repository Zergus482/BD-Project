#!/usr/bin/env sh
# Мягкая остановка процесса, слушающего TCP-порт (по умолчанию 8766).
# Сначала SIGTERM (как kill -TERM), даёт серверу закрыть сокет и libpq.
#
# Использование: ./scripts/stop-lms-server.sh [порт]
# Требуется: fuser (psmisc) или lsof — на многих Linux есть один из них.

PORT="${1:-8766}"

if command -v fuser >/dev/null 2>&1; then
  echo "Отправляю SIGTERM процессам на TCP $PORT/tcp (fuser)..."
  if fuser -TERM "${PORT}/tcp" 2>/dev/null; then
    :
  else
    echo "Никто не слушает $PORT/tcp или нет прав (попробуйте sudo)."
  fi
  exit 0
fi

if command -v lsof >/dev/null 2>&1; then
  PIDS=$(lsof -t -iTCP:"$PORT" -sTCP:LISTEN 2>/dev/null)
  if [ -z "$PIDS" ]; then
    echo "Порт $PORT не слушается (lsof)."
    exit 0
  fi
  echo "SIGTERM -> PID: $PIDS"
  for p in $PIDS; do kill -TERM "$p" 2>/dev/null || true; done
  exit 0
fi

echo "Установите psmisc (fuser) или lsof, либо остановите вручную: Ctrl+C в терминале сервера или kill -TERM <pid>"
exit 1
