"""Integration check for the two C executables; uses a separate FIFO directory."""
import asyncio
import os
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent


async def check(directory):
    processes = []

    async def start(program, *args):
        process = await asyncio.create_subprocess_exec(
            HERE / program, *args, env={**os.environ, "OS_CHAT_DIR": directory},
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        processes.append(process)
        return process

    async def expect(process, text):
        while True:
            line = await process.stdout.readline()
            if not line:
                error = (await process.stderr.read()).decode()
                raise AssertionError(f"Ожидалось {text!r}. {error}")
            if line.decode().rstrip("\r\n") == text:
                return

    async def login(name):
        client = await start("client", name)
        await asyncio.wait_for(expect(client, f"Вход: {name}"), 4)
        return client

    def send(client, line):
        client.stdin.write((line + "\n").encode())

    async def quit_client(client):
        send(client, "/quit")
        assert await asyncio.wait_for(client.wait(), 6) == 0, (client.returncode, await client.stderr.read(), await client.stdout.read())

    try:
        server = await start("server")
        await expect(server, "Сервер запущен")
        alice = await login("alice")
        bob = await login("bob")
        duplicate = await start("client", "alice")
        assert await duplicate.wait() != 0
        print("Повторный вход под занятым логином отклонён.")

        send(alice, "/send bob Привет, Борис!")
        await expect(bob, "alice: Привет, Борис!")
        send(bob, "/send alice Привет, Алиса!")
        await expect(alice, "bob: Привет, Алиса!")
        print("Оба клиента получили ответ без ввода дополнительной команды.")

        begin = time.monotonic()
        send(alice, "/after 2 bob После выхода")
        await quit_client(alice)
        assert time.monotonic() - begin < 2, "Отправитель должен выйти до срока доставки"
        await expect(bob, "alice: После выхода")
        elapsed = time.monotonic() - begin
        assert elapsed >= 2
        print(f"Отправитель вышел. Доставка при задержке 2 с: {elapsed:.3f} с.")

        send(bob, "/after 1 bob Себе на потом")
        await quit_client(bob)
        await asyncio.sleep(1.2)
        bob = await login("bob")
        await expect(bob, "bob: Себе на потом")
        print("Напоминание доставлено после повторного входа.")

        send(bob, "/send newcomer Офлайн")
        await expect(bob, "Сообщение принято")
        newcomer = await login("newcomer")
        await expect(newcomer, "bob: Офлайн")
        await quit_client(newcomer)
        await quit_client(bob)
        print("Сообщение новому пользователю доставлено при первом входе.")
        server.terminate()
        assert await server.wait() == 0
        assert not list(Path(directory).glob("reply-*"))
        assert not (Path(directory) / "requests").exists()
    finally:
        for process in processes:
            if process.returncode is None:
                process.kill()
        await asyncio.gather(*(process.wait() for process in processes))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        asyncio.run(asyncio.wait_for(check(directory), timeout=20))
