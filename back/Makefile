CC = gcc
CFLAGS = -Wall -std=c23 -g -Wno-deprecated-declarations
LDFLAGS = -lsqlite3 -lssl -lcrypto
DB_DIR = db
SERVER_DIR = server
DB_TARGET = $(DB_DIR)/init_db
SERVER_TARGET = $(SERVER_DIR)/server
DB_SOURCE = $(DB_DIR)/magazine_db.sql
DB_FILE = magazine.db

.PHONY: all clean init run check build test help

all: $(DB_TARGET) $(SERVER_TARGET)

$(DB_TARGET): $(DB_DIR)/init_db.c
	@echo "Сборка утилиты БД..."
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
	@echo "✓ Утилита БД собрана: $@"

$(SERVER_TARGET): $(SERVER_DIR)/server.c $(SERVER_DIR)/auth.c
	@echo "Сборка сервера..."
	$(CC) $(CFLAGS) -o $@ $(SERVER_DIR)/server.c $(SERVER_DIR)/auth.c $(LDFLAGS)
	@echo "✓ Сервер собран: $@"

init: $(DB_TARGET) $(DB_SOURCE)
	@echo "Инициализация БД..."
	@if [ ! -f "$(DB_SOURCE)" ]; then \
		echo "Ошибка: файл $(DB_SOURCE) не найден!"; \
		echo "Создайте файл $(DB_SOURCE) в директории $(DB_DIR)"; \
		exit 1; \
	fi
	@echo "Удаление старой БД..."
	@rm -f ../$(DB_FILE) 2>/dev/null || true
	@rm -f $(DB_FILE) 2>/dev/null || true
	@echo "Создание новой БД из magazine_db.sql..."
	@cd $(DB_DIR) && ./init_db
	@if [ -f "../$(DB_FILE)" ]; then \
		echo "✓ БД создана: ../$(DB_FILE)"; \
	elif [ -f "$(DB_FILE)" ]; then \
		echo "✓ БД создана: $(DB_FILE)"; \
	else \
		echo "Ошибка: БД не создана!"; \
		exit 1; \
	fi

run: $(SERVER_TARGET)
	@echo "Запуск сервера..."
	@if [ ! -f "../$(DB_FILE)" ] && [ ! -f "$(DB_FILE)" ]; then \
		echo "Ошибка: файл БД не найден!"; \
		echo "Выполните сначала: make init"; \
		exit 1; \
	fi
	@cd $(SERVER_DIR) && ./server

check:
	@echo "=== ПРОВЕРКА БД ==="
	@if [ -f "../$(DB_FILE)" ]; then \
		DB_PATH="../$(DB_FILE)"; \
	elif [ -f "$(DB_FILE)" ]; then \
		DB_PATH="$(DB_FILE)"; \
	else \
		echo "БД не найдена! Выполните: make init"; \
		exit 1; \
	fi; \
	echo "Файл БД: $$DB_PATH"; \
	echo ""; \
	echo "Таблицы:"; \
	sqlite3 "$$DB_PATH" ".tables"; \
	echo ""; \
	echo "Количество записей:"; \
	sqlite3 "$$DB_PATH" "SELECT 'Товары:       ' || COUNT(*) FROM products;"; \
	sqlite3 "$$DB_PATH" "SELECT 'Пользователи:  ' || COUNT(*) FROM users;"; \
	sqlite3 "$$DB_PATH" "SELECT 'Категории:    ' || COUNT(*) FROM categories;"; \
	sqlite3 "$$DB_PATH" "SELECT 'Корзины:      ' || COUNT(*) FROM cards;"; \
	sqlite3 "$$DB_PATH" "SELECT 'Заказы:       ' || COUNT(*) FROM orders;"; \
	echo ""; \
	echo "Тестовые пользователи:"; \
	sqlite3 "$$DB_PATH" "SELECT id, login, role FROM users;"; \
	echo ""; \
	echo "Пример товаров:"; \
	sqlite3 "$$DB_PATH" "SELECT article, name, brand, price, total_quantity FROM products LIMIT 5;"

test-auth:
	@echo "=== ТЕСТ АУТЕНТИФИКАЦИИ ==="
	@if [ -f "../$(DB_FILE)" ]; then \
		DB_PATH="../$(DB_FILE)"; \
	elif [ -f "$(DB_FILE)" ]; then \
		DB_PATH="$(DB_FILE)"; \
	else \
		echo "БД не найдена!"; \
		exit 1; \
	fi; \
	echo "Тестовые пользователи:"; \
	echo "  Логин: sec (роль: s) - пароль: password"; \
	echo "  Логин: admin (роль: a) - пароль: password"; \
	echo "  Логин: oper (роль: o) - пароль: password"; \
	echo "  Логин: ivan (роль: u) - пароль: password123"; \
	echo "  Логин: anna (роль: u) - пароль: password123"; \
	echo ""; \
	echo "Хэши паролей:"; \
	sqlite3 "$$DB_PATH" "SELECT login, substr(password_hash, 1, 30) || '...' FROM users;"

clean:
	@echo "Очистка проекта..."
	@rm -f $(DB_TARGET) $(SERVER_TARGET) 2>/dev/null || true
	@rm -f $(DB_DIR)/*.o $(SERVER_DIR)/*.o 2>/dev/null || true
	@rm -f *~ 2>/dev/null || true
	@echo "✓ Очистка выполнена"

clean-all: clean
	@echo "Удаление файлов БД..."
	@rm -f ../$(DB_FILE) $(DB_FILE) 2>/dev/null || true
	@rm -f magazine_dump_*.sql 2>/dev/null || true
	@echo "✓ Все файлы удалены"

help:
	@echo "Доступные команды:"
	@echo "  make all       - собрать всё"
	@echo "  make init      - инициализировать БД из magazine_db.sql"
	@echo "  make run       - запустить сервер"
	@echo "  make check     - проверить состояние БД"
	@echo "  make test-auth - показать тестовых пользователей"
	@echo "  make clean     - удалить скомпилированные файлы"
	@echo "  make clean-all - удалить всё, включая БД"
	@echo "  make help      - показать эту справку"
	@echo ""
	@echo "Тестовые пользователи:"
	@echo "  • sec/admin/oper - пароль: password"
	@echo "  • ivan/anna     - пароль: password123"
	@echo ""
	@echo "Типичный рабочий процесс:"
	@echo "  1. make init      # создать БД"
	@echo "  2. make run       # запустить сервер"
	@echo "  3. Открыть http://localhost:8080 в браузере"
	@echo "  4. Войти под пользователем ivan/password123"
	@echo "  5. Добавить товары в корзину и оформить заказ"
	@echo ""
	@echo "API endpoints:"
	@echo "  Основные:"
	@echo "    GET  /api/products          - список товаров"
	@echo "    GET  /api/search?q=TS001    - поиск товаров"
	@echo "    POST /api/login             - вход"
	@echo "    POST /api/register          - регистрация"
	@echo "  Пользовательские:"
	@echo "    GET  /api/user/cart?user_id=ID    - корзина"
	@echo "    POST /api/user/cart/add           - добавить в корзину"
	@echo "    POST /api/user/cart/remove        - удалить из корзины"
	@echo "    POST /api/user/order/create       - оформить заказ"
	@echo "    GET  /api/user/orders?user_id=ID  - мои заказы"