#include <stdio.h>
#include <stdlib.h>
#include <sqlite3.h>
#include <string.h>
#include <unistd.h>

int execute_sql_from_string(sqlite3 *db, const char *sql) {
    char *err_msg = 0;
    int rc = sqlite3_exec(db, sql, 0, 0, &err_msg);
    
    if (rc != SQLITE_OK) {
        fprintf(stderr, "SQL ошибка: %s\n", err_msg);
        sqlite3_free(err_msg);
        return 1;
    }
    
    return 0;
}

int execute_sql_file(sqlite3 *db, const char *filename) {
    FILE *file = fopen(filename, "r");
    if (file == NULL) {
        fprintf(stderr, "Не удалось открыть файл %s\n", filename);
        return 1;
    }
    
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);
    
    char *sql = (char*)malloc(file_size + 1);
    if (sql == NULL) {
        fprintf(stderr, "Ошибка выделения памяти\n");
        fclose(file);
        return 1;
    }
    
    size_t read_size = fread(sql, 1, file_size, file);
    sql[read_size] = '\0';
    fclose(file);
    
    int result = execute_sql_from_string(db, sql);
    
    free(sql);
    return result;
}

int main() {
    sqlite3 *db;
    char *db_path = "../magazine.db";
    
    // Удаляем старую БД если существует
    if (access(db_path, F_OK) != -1) {
        printf("Удаление старой БД...\n");
        remove(db_path);
    }
    
    int rc = sqlite3_open(db_path, &db);
    
    if (rc != SQLITE_OK) {
        fprintf(stderr, "Не удалось открыть БД (%s): %s\n", db_path, sqlite3_errmsg(db));
        return 1;
    }
    
    printf("БД создана: %s\n", db_path);
    
    // Включаем поддержку внешних ключей
    rc = sqlite3_exec(db, "PRAGMA foreign_keys = ON;", 0, 0, NULL);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "Ошибка включения foreign keys\n");
        sqlite3_close(db);
        return 1;
    }
    
    // Выполняем основную схему БД из magazine_db.sql
    printf("\nСоздание структуры БД...\n");
    if (execute_sql_file(db, "magazine_db.sql") != 0) {
        fprintf(stderr, "Ошибка при выполнении magazine_db.sql\n");
        sqlite3_close(db);
        return 1;
    }
    printf("✓ Основная структура создана\n");
    
    // Проверяем созданные таблицы
    printf("\nПроверка созданных таблиц...\n");
    sqlite3_stmt *stmt;
    const char *tables_sql = "SELECT name FROM sqlite_master WHERE type='table' ORDER BY name;";
    
    if (sqlite3_prepare_v2(db, tables_sql, -1, &stmt, NULL) == SQLITE_OK) {
        printf("Таблицы в БД:\n");
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            printf("  - %s\n", (const char*)sqlite3_column_text(stmt, 0));
        }
        sqlite3_finalize(stmt);
    }
    
    // Проверяем количество записей
    printf("\nКоличество записей:\n");
    const char *count_queries[] = {
        "SELECT COUNT(*) FROM users",
        "SELECT COUNT(*) FROM products",
        "SELECT COUNT(*) FROM categories",
        "SELECT COUNT(*) FROM cards",
        "SELECT COUNT(*) FROM orders"
    };
    
    const char *table_names[] = {
        "users", "products", "categories", "cards", "orders"
    };
    
    for (int i = 0; i < 5; i++) {
        if (sqlite3_prepare_v2(db, count_queries[i], -1, &stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                printf("  %-12s: %d\n", table_names[i], sqlite3_column_int(stmt, 0));
            }
            sqlite3_finalize(stmt);
        }
    }
    
    // Показываем тестовых пользователей (теперь по login, а не username)
    printf("\nТестовые пользователи:\n");
    printf("  (пароль для всех: 'password' для sec/admin/oper, 'password123' для остальных)\n");
    const char *users_sql = "SELECT id, login, role FROM users;";
    if (sqlite3_prepare_v2(db, users_sql, -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *role_text = "";
            const char *role = (const char*)sqlite3_column_text(stmt, 2);
            if (role) {
                if (strcmp(role, "s") == 0) role_text = "Администратор безопасности";
                else if (strcmp(role, "a") == 0) role_text = "Администратор БД";
                else if (strcmp(role, "o") == 0) role_text = "Оператор БД";
                else if (strcmp(role, "u") == 0) role_text = "Пользователь";
            }
            
            printf("  %d. %s - роль: %s (%s)\n", 
                   sqlite3_column_int(stmt, 0),
                   (const char*)sqlite3_column_text(stmt, 1),
                   role_text,
                   role);
        }
        sqlite3_finalize(stmt);
    }
    
    // Показываем несколько товаров для примера
    printf("\nПример товаров:\n");
    const char *products_sql = "SELECT article, name, brand, price, total_quantity FROM products LIMIT 5;";
    if (sqlite3_prepare_v2(db, products_sql, -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *brand = (const char*)sqlite3_column_text(stmt, 2);
            const char *brand_display = brand ? brand : "без бренда";
            
            printf("  %s - %s (%s) - %.2f руб. (остаток: %d шт.)\n",
                   (const char*)sqlite3_column_text(stmt, 0),
                   (const char*)sqlite3_column_text(stmt, 1),
                   brand_display,
                   sqlite3_column_double(stmt, 3),
                   sqlite3_column_int(stmt, 4));
        }
        sqlite3_finalize(stmt);
    }
    
    // Показываем пример заказов
    printf("\nПример заказов:\n");
    const char *orders_sql = "SELECT o.id, u.login, o.product_name, o.quantity, o.total_price, o.status FROM orders o JOIN users u ON o.user_id = u.id LIMIT 3;";
    if (sqlite3_prepare_v2(db, orders_sql, -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *status = (const char*)sqlite3_column_text(stmt, 5);
            const char *status_text = "";
            if (status) {
                if (strcmp(status, "pending") == 0) status_text = "Ожидает";
                else if (strcmp(status, "processing") == 0) status_text = "В обработке";
                else if (strcmp(status, "shipped") == 0) status_text = "Отправлен";
                else if (strcmp(status, "delivered") == 0) status_text = "Доставлен";
                else if (strcmp(status, "cancelled") == 0) status_text = "Отменен";
            }
            
            printf("  Заказ #%d: %s - %s x%d = %.2f руб. (статус: %s)\n",
                   sqlite3_column_int(stmt, 0),
                   (const char*)sqlite3_column_text(stmt, 1),
                   (const char*)sqlite3_column_text(stmt, 2),
                   sqlite3_column_int(stmt, 3),
                   sqlite3_column_double(stmt, 4),
                   status_text);
        }
        sqlite3_finalize(stmt);
    }
    
    sqlite3_close(db);
    printf("\nГотово! БД создана и заполнена: %s\n", db_path);
    printf("\nДля входа используйте:\n");
    printf("  Логин: sec / admin / oper / ivan / anna\n");
    printf("  Пароль: password (для sec/admin/oper) или password123 (для ivan/anna)\n");
    printf("\nРоли пользователей:\n");
    printf("  sec   - Администратор безопасности (может создавать пользователей и менять роли)\n");
    printf("  admin - Администратор БД (может создавать дампы и восстанавливать БД)\n");
    printf("  oper  - Оператор БД (может управлять товарами, категориями и заказами)\n");
    printf("  ivan/anna - Обычные пользователи (могут только просматривать и покупать)\n");
    printf("\nНовая структура БД:\n");
    printf("  Таблица 'users' - поля: id, login, password_hash, role, created_at\n");
    printf("  Таблица 'products' - поля: id, article, name, brand, description, price, category_id, image_url, total_quantity, created_at\n");
    printf("  Таблица 'categories' - поля: id, name\n");
    printf("  Таблица 'cards' - поля: id, user_id, product_id, quantity, added_at\n");
    printf("  Таблица 'orders' - поля: id, cart_id, user_id, product_id, product_name, quantity, total_price, status, created_at\n");
    printf("\nДля поиска товаров используйте:\n");
    printf("  По артикулу: TS001, JE001, SN001, SN002, SN003\n");
    printf("  По названию: Nike, Adidas, Puma, Футболка, Кроссовки\n");
    printf("  По бренду: Nike, Adidas, Puma, Levis, Zara\n");
    printf("\nИзображения товаров доступны по адресу:\n");
    printf("  http://localhost:8080/images/tsh-nike-bl.jpg\n");
    printf("  http://localhost:8080/images/tsh-adi.jpg\n");
    printf("  http://localhost:8080/images/tsh-puma.jpg\n");
    printf("  http://localhost:8080/images/levis501.jpg\n");
    printf("  http://localhost:8080/images/au.jpg\n");
    printf("  http://localhost:8080/images/pumarsx.jpg\n");
    printf("  http://localhost:8080/images/default.jpg\n");
    printf("\nДля тестирования поиска:\n");
    printf("  Контекстный поиск: /api/search?q=TS001 (по артикулу)\n");
    printf("  Атрибутивный поиск: /api/search?q=Nike (по названию/бренду)\n");
    printf("  Универсальный поиск: /api/search?q=001 (найдет по артикулу)\n");
    printf("\nАдмин-панель доступна после входа под соответствующими ролями:\n");
    printf("  sec   - http://localhost:8080 -> Войти как sec -> Админ-панель\n");
    printf("  admin - http://localhost:8080 -> Войти как admin -> Админ-панель\n");
    printf("  oper  - http://localhost:8080 -> Войти как oper -> Админ-панель\n");
    
    return 0;
}