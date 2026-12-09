
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <SPI.h>
#include <SD.h>
#include <TinyGPSPlus.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <vector>

// =====================================================
// 1. CONFIGURACOES DO PROJETO
// =====================================================

// Wi-Fi
const char* ssid = "SEU_WIFI";
const char* password = "SUA_SENHA";

// Token da API Olho Vivo
const char* token = "SEU_TOKEN_AQUI";

// Endereco base da API
const char* API_BASE =
    "https://api.olhovivo.sptrans.com.br/v2.1";

// GPS: UART1
HardwareSerial MinhaSerial1(1);
TinyGPSPlus gps;

// Pinos GPS
const int GPS_RX = 4;
const int GPS_TX = 2;

// Cartao SD
// GPIO 5 e um exemplo para ESP32 DevKit.
// Confira o pino CS adequado para sua placa.
const int SD_CS = 5;

// Cliente HTTPS
WiFiClientSecure cliente;

// Arquivos
File arquivo;

// Cookie de autenticacao
String cookie = "";

// Estado do sistema
int estado = 0;

// Dados do ponto mais proximo
String nomeParadaMaisProxima = "";
String stopIdMaisProximo = "";

double latitudeParada = 0;
double longitudeParada = 0;

int codigoParadaSPTrans = 0;

// =====================================================
// 2. ESTRUTURAS DE DADOS
// =====================================================

struct Ponto {
    String nome;
    String id;
    double latitude;
    double longitude;
    double distancia;
};

// =====================================================
// 3. LEITURA E TRATAMENTO DE CSV
// =====================================================

// Divide uma linha CSV respeitando campos entre aspas.
// Tambem trata aspas duplas escapadas.
std::vector<String> separarCSV(String linha) {

    std::vector<String> campos;

    String campo = "";
    bool dentroAspas = false;

    for (int i = 0; i < linha.length(); i++) {

        char c = linha[i];

        if (c == '"') {

            if (dentroAspas &&
                i + 1 < linha.length() &&
                linha[i + 1] == '"') {

                campo += '"';
                i++;

            } else {

                dentroAspas = !dentroAspas;
            }

        } else if (c == ',' && !dentroAspas) {

            campos.push_back(campo);
            campo = "";

        } else {

            campo += c;
        }
    }

    campos.push_back(campo);

    return campos;
}


// Localiza a posicao de uma coluna pelo nome.
int encontrarColuna(
    const std::vector<String>& cabecalho,
    String nome
) {

    nome.trim();

    for (int i = 0; i < cabecalho.size(); i++) {

        String coluna = cabecalho[i];
        coluna.trim();

        // Remove BOM UTF-8, caso exista.
        if (i == 0 && coluna.length() > 0 &&
            (unsigned char)coluna[0] == 0xEF) {
            coluna = coluna.substring(3);
        }

        if (coluna == nome) {
            return i;
        }
    }

    return -1;
}


// Retorna um campo sem ultrapassar os limites do vetor.
String obterCampo(
    const std::vector<String>& campos,
    int indice
) {

    if (indice < 0 || indice >= campos.size()) {
        return "";
    }

    return campos[indice];
}


// =====================================================
// 4. CALCULO DE DISTANCIA GPS
// =====================================================

// Calcula a distancia entre duas coordenadas
// utilizando a formula de Haversine.
// Resultado em metros.

double calcularDistancia(
    double lat1,
    double lon1,
    double lat2,
    double lon2
) {

    const double raioTerra = 6371000.0;

    double dLat = radians(lat2 - lat1);
    double dLon = radians(lon2 - lon1);

    double a =
        sin(dLat / 2) * sin(dLat / 2) +
        cos(radians(lat1)) *
        cos(radians(lat2)) *
        sin(dLon / 2) *
        sin(dLon / 2);

    double c =
        2 * atan2(sqrt(a), sqrt(1 - a));

    return raioTerra * c;
}


// =====================================================
// 5. LEITURA DO GPS
// =====================================================

// Mantem o GPS sendo atualizado.
// Retorna true quando existe uma coordenada valida.

bool obterLocalizacaoGPS(unsigned long tempoMaximo = 30000) {

    Serial.println("\nObtendo localizacao GPS...");

    unsigned long inicio = millis();

    while (millis() - inicio < tempoMaximo) {

        while (MinhaSerial1.available() > 0) {
            gps.encode(MinhaSerial1.read());
        }

        if (gps.location.isValid() &&
            gps.location.age() < 5000) {

            Serial.println("Localizacao GPS encontrada!");

            Serial.print("Latitude: ");
            Serial.println(gps.location.lat(), 6);

            Serial.print("Longitude: ");
            Serial.println(gps.location.lng(), 6);

            return true;
        }

        delay(10);
    }

    Serial.println("Tempo esgotado: GPS sem localizacao valida.");

    return false;
}


// =====================================================
// 6. BUSCAR PONTO MAIS PROXIMO NO CARTAO SD
// =====================================================

// Abre stops.txt e procura o ponto mais proximo
// das coordenadas atuais do GPS.

bool encontrarPontoMaisProximo() {

    if (!SD.exists("/stops.txt")) {

        Serial.println("Arquivo stops.txt nao encontrado.");

        return false;
    }

    arquivo = SD.open("/stops.txt", FILE_READ);

    if (!arquivo) {

        Serial.println("Erro ao abrir stops.txt.");

        return false;
    }

    // Leitura do cabecalho.
    String cabecalhoTexto = arquivo.readStringUntil('\n');

    std::vector<String> cabecalho =
        separarCSV(cabecalhoTexto);

    int colId = encontrarColuna(cabecalho, "stop_id");
    int colNome = encontrarColuna(cabecalho, "stop_name");
    int colLat = encontrarColuna(cabecalho, "stop_lat");
    int colLon = encontrarColuna(cabecalho, "stop_lon");

    if (colId < 0 || colNome < 0 ||
        colLat < 0 || colLon < 0) {

        Serial.println("Cabecalho GTFS invalido em stops.txt.");

        arquivo.close();

        return false;
    }

    Ponto melhorPonto;

    melhorPonto.distancia = -1;

    // Percorre o arquivo sem carregar tudo na memoria.
    while (arquivo.available()) {

        String linha = arquivo.readStringUntil('\n');

        linha.trim();

        if (linha.length() == 0) {
            continue;
        }

        std::vector<String> campos = separarCSV(linha);

        String id = obterCampo(campos, colId);
        String nome = obterCampo(campos, colNome);

        double lat = obterCampo(campos, colLat).toDouble();
        double lon = obterCampo(campos, colLon).toDouble();

        if (nome.length() == 0 ||
            lat < -90 || lat > 90 ||
            lon < -180 || lon > 180 ||
            (lat == 0 && lon == 0)) {

            continue;
        }

        double distancia = calcularDistancia(
            gps.location.lat(),
            gps.location.lng(),
            lat,
            lon
        );

        if (melhorPonto.distancia < 0 ||
            distancia < melhorPonto.distancia) {

            melhorPonto.nome = nome;
            melhorPonto.id = id;
            melhorPonto.latitude = lat;
            melhorPonto.longitude = lon;
            melhorPonto.distancia = distancia;
        }
    }

    arquivo.close();

    if (melhorPonto.distancia < 0) {

        Serial.println("Nenhum ponto valido encontrado.");

        return false;
    }

    nomeParadaMaisProxima = melhorPonto.nome;
    stopIdMaisProximo = melhorPonto.id;

    latitudeParada = melhorPonto.latitude;
    longitudeParada = melhorPonto.longitude;

    Serial.println("\nPONTO MAIS PROXIMO:");

    Serial.print("Nome: ");
    Serial.println(nomeParadaMaisProxima);

    Serial.print("ID GTFS: ");
    Serial.println(stopIdMaisProximo);

    Serial.print("Distancia: ");
    Serial.print(melhorPonto.distancia, 2);
    Serial.println(" metros");

    return true;
}


// =====================================================
// 7. CONEXAO WI-FI
// =====================================================

bool conectarWiFi() {

    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }

    Serial.println("Conectando ao Wi-Fi...");

    WiFi.begin(ssid, password);

    unsigned long inicio = millis();

    while (WiFi.status() != WL_CONNECTED &&
           millis() - inicio < 20000) {

        delay(500);
        Serial.print(".");
    }

    if (WiFi.status() == WL_CONNECTED) {

        Serial.println("\nWi-Fi conectado!");

        Serial.print("IP: ");
        Serial.println(WiFi.localIP());

        return true;
    }

    Serial.println("\nFalha na conexao Wi-Fi.");

    return false;
}


// =====================================================
// 8. AUTENTICACAO SPTRANS
// =====================================================

bool fazerLogin() {

    if (!conectarWiFi()) {
        return false;
    }

    HTTPClient http;

    String endereco =
        String(API_BASE) +
        "/Login/Autenticar?token=" +
        String(token);

    http.setTimeout(12000);

    const char* headers[] = {"Set-Cookie"};

    http.collectHeaders(headers, 1);

    if (!http.begin(cliente, endereco)) {

        Serial.println("Erro ao iniciar autenticacao.");

        return false;
    }

    Serial.println("\nAutenticando na API SPTrans...");

    int codigoHTTP = http.POST("");

    bool autenticado = false;

    if (codigoHTTP == HTTP_CODE_OK) {

        String resposta = http.getString();

        resposta.trim();

        String novoCookie = http.header("Set-Cookie");

        // Mantem somente o primeiro par nome=valor.
        int separador = novoCookie.indexOf(';');

        if (separador >= 0) {
            novoCookie = novoCookie.substring(0, separador);
        }

        if (resposta == "true" && novoCookie.length() > 0) {

            cookie = novoCookie;

            autenticado = true;

            Serial.println("Autenticacao realizada com sucesso!");

        } else {

            Serial.println("A API nao confirmou a autenticacao.");

            Serial.print("Resposta: ");
            Serial.println(resposta);

            if (novoCookie.length() > 0) {
                cookie = novoCookie;
            }
        }

    } else {

        Serial.print("Erro de autenticacao HTTP: ");
        Serial.println(codigoHTTP);
    }

    http.end();

    return autenticado;
}


// =====================================================
// 9. REQUISICAO GET NA API
// =====================================================

// Realiza uma requisicao GET utilizando a sessao autenticada.

bool fazerGET(
    String endpoint,
    String& resposta
) {

    if (!conectarWiFi()) {
        return false;
    }

    if (cookie.length() == 0) {

        Serial.println("Sessao inexistente. Fazendo login...");

        if (!fazerLogin()) {
            return false;
        }
    }

    HTTPClient http;

    String endereco = String(API_BASE) + endpoint;

    http.setTimeout(15000);

    if (!http.begin(cliente, endereco)) {

        Serial.println("Erro ao iniciar requisicao HTTPS.");

        return false;
    }

    http.addHeader("Cookie", cookie);

    int codigoHTTP = http.GET();

    if (codigoHTTP == HTTP_CODE_OK) {

        resposta = http.getString();

        http.end();

        return true;
    }

    Serial.print("Erro HTTP: ");
    Serial.println(codigoHTTP);

    http.end();

    // Se a sessao expirou, tenta autenticar novamente.
    if (codigoHTTP == 401 || codigoHTTP == 403) {

        cookie = "";

        if (fazerLogin()) {

            return fazerGET(endpoint, resposta);
        }
    }

    return false;
}


// =====================================================
// 10. CODIFICACAO DE URL
// =====================================================

String codificarURL(String texto) {

    String resultado = "";

    const char hex[] = "0123456789ABCDEF";

    for (int i = 0; i < texto.length(); i++) {

        uint8_t c = (uint8_t)texto[i];

        if ((c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' ||
            c == '.' || c == '~') {

            resultado += (char)c;

        } else {

            resultado += '%';
            resultado += hex[c >> 4];
            resultado += hex[c & 0x0F];
        }
    }

    return resultado;
}


// =====================================================
// 11. BUSCAR CODIGO OFICIAL DA PARADA NA SPTRANS
// =====================================================

// O ID do GTFS nao e necessariamente o codigo da SPTrans.
// Por isso, pesquisamos o nome da parada na API e comparamos
// as coordenadas retornadas com a localizacao do GPS.

bool buscarCodigoParadaSPTrans() {

    if (nomeParadaMaisProxima.length() == 0) {
        return false;
    }

    Serial.println("\nLocalizando codigo oficial na SPTrans...");

    String resposta;

    String endpoint =
        "/Parada/Buscar?termosBusca=" +
        codificarURL(nomeParadaMaisProxima);

    if (!fazerGET(endpoint, resposta)) {

        Serial.println("Falha ao consultar paradas.");

        return false;
    }

    DynamicJsonDocument documento(16000);

    DeserializationError erro =
        deserializeJson(documento, resposta);

    if (erro) {

        Serial.println("Erro ao interpretar paradas JSON.");

        return false;
    }

    if (!documento.is<JsonArray>()) {

        Serial.println("Resposta inesperada da API.");

        return false;
    }

    JsonArray paradas = documento.as<JsonArray>();

    double menorDistancia = 999999;

    int melhorCodigo = 0;

    String melhorNome = "";

    // Escolhe a parada retornada pela API mais proxima
    // da posicao real do usuario.
    for (JsonObject parada : paradas) {

        if (!parada["cp"].is<int>()) {
            continue;
        }

        int codigo = parada["cp"].as<int>();

        double lat = parada["py"] | 0.0;
        double lon = parada["px"] | 0.0;

        if (codigo <= 0 ||
            lat < -90 || lat > 90 ||
            lon < -180 || lon > 180 ||
            (lat == 0 && lon == 0)) {

            continue;
        }

        double distancia = calcularDistancia(
            gps.location.lat(),
            gps.location.lng(),
            lat,
            lon
        );

        if (distancia < menorDistancia) {

            menorDistancia = distancia;

            melhorCodigo = codigo;

            melhorNome = parada["np"].as<String>();
        }
    }

    // Evita associar um ponto distante por engano.
    // Ajuste o limite conforme a qualidade da base local.
    if (melhorCodigo == 0 || menorDistancia > 500) {

        Serial.println("Nenhuma parada compativel encontrada.");

        Serial.println("A busca SPTrans pode nao incluir este ponto.");

        return false;
    }

    codigoParadaSPTrans = melhorCodigo;

    nomeParadaMaisProxima = melhorNome;

    Serial.println("\nPARADA IDENTIFICADA NA SPTRANS:");

    Serial.print("Nome: ");
    Serial.println(nomeParadaMaisProxima);

    Serial.print("Codigo oficial: ");
    Serial.println(codigoParadaSPTrans);

    Serial.print("Distancia da sua localizacao: ");
    Serial.print(menorDistancia, 2);
    Serial.println(" metros");

    return true;
}


// =====================================================
// 12. CONSULTAR PREVISOES DE CHEGADA
// =====================================================

// Consulta todas as linhas que atendem ao ponto.
// Mostra as previsoes retornadas pela API.

void consultarQuadroHorarios() {

    if (codigoParadaSPTrans <= 0) {

        Serial.println("Codigo SPTrans da parada indisponivel.");

        return;
    }

    Serial.println("\n======================================");
    Serial.println("       PREVISAO DE CHEGADA");
    Serial.println("======================================");

    String resposta;

    String endpoint =
        "/Previsao/Parada?codigoParada=" +
        String(codigoParadaSPTrans);

    if (!fazerGET(endpoint, resposta)) {

        Serial.println("Falha ao consultar previsoes.");

        return;
    }

    DynamicJsonDocument documento(30000);

    DeserializationError erro =
        deserializeJson(documento, resposta);

    if (erro) {

        Serial.println("Erro ao interpretar previsoes JSON.");

        return;
    }

    JsonObject ponto = documento["p"];

    if (ponto.isNull()) {

        Serial.println("Dados do ponto nao encontrados.");

        return;
    }

    Serial.print("\nPonto: ");
    Serial.println(ponto["np"].as<String>());

    Serial.print("Codigo: ");
    Serial.println(ponto["cp"].as<int>());

    Serial.print("Horario de referencia da API: ");
    Serial.println(documento["hr"].as<String>());

    JsonArray linhas = ponto["l"].as<JsonArray>();

    if (linhas.isNull() || linhas.size() == 0) {

        Serial.println("\nNenhuma linha encontrada.");

        return;
    }

    Serial.println("\nLINHAS DISPONIVEIS:");

    // Percorre todas as linhas que atendem a parada.
    for (JsonObject linha : linhas) {

        Serial.println("\n--------------------------------");

        Serial.print("Linha: ");
        Serial.println(linha["c"].as<String>());

        Serial.print("Origem: ");
        Serial.println(linha["lt1"].as<String>());

        Serial.print("Destino: ");
        Serial.println(linha["lt0"].as<String>());

        Serial.print("Veiculos identificados: ");
        Serial.println(linha["qv"] | 0);

        JsonArray veiculos = linha["vs"].as<JsonArray>();

        if (veiculos.isNull() || veiculos.size() == 0) {

            Serial.println("Sem previsoes de veiculos no momento.");

            continue;
        }

        for (JsonObject veiculo : veiculos) {

            Serial.println("\nVeiculo:");

            Serial.print("Prefixo: ");
            Serial.println(veiculo["p"].as<String>());

            Serial.print("Chegada prevista: ");
            Serial.println(veiculo["t"].as<String>());

            bool acessivel = veiculo["a"] | false;

            Serial.print("Acessibilidade: ");

            Serial.println(acessivel ? "Sim" : "Nao");
        }
    }

    Serial.println("\n======================================");
    Serial.println("       FIM DA CONSULTA");
    Serial.println("======================================");
}


// =====================================================
// 13. CONSULTAR LINHA NO ARQUIVO ROUTES.TXT
// =====================================================

// Procura uma linha pelo route_short_name e apresenta
// as informacoes cadastradas no GTFS.

void consultarLinhaOnibus() {

    Serial.println("\nDigite o numero da linha:");

    String linhaDesejada = Serial.readStringUntil('\n');

    linhaDesejada.trim();

    if (linhaDesejada.length() == 0) {

        Serial.println("Numero de linha invalido.");

        return;
    }

    if (!SD.exists("/routes.txt")) {

        Serial.println("Arquivo routes.txt nao encontrado.");

        return;
    }

    arquivo = SD.open("/routes.txt", FILE_READ);

    if (!arquivo) {

        Serial.println("Erro ao abrir routes.txt.");

        return;
    }

    String cabecalhoTexto = arquivo.readStringUntil('\n');

    std::vector<String> cabecalho =
        separarCSV(cabecalhoTexto);

    int colNumero = encontrarColuna(
        cabecalho, "route_short_name"
    );

    int colNome = encontrarColuna(
        cabecalho, "route_long_name"
    );

    int colTipo = encontrarColuna(
        cabecalho, "route_type"
    );

    int colCor = encontrarColuna(
        cabecalho, "route_color"
    );

    int colCorTexto = encontrarColuna(
        cabecalho, "route_text_color"
    );

    if (colNumero < 0) {

        Serial.println("Coluna route_short_name nao encontrada.");

        arquivo.close();

        return;
    }

    bool encontrada = false;

    while (arquivo.available()) {

        String linha = arquivo.readStringUntil('\n');

        linha.trim();

        if (linha.length() == 0) {
            continue;
        }

        std::vector<String> campos = separarCSV(linha);

        String numero = obterCampo(campos, colNumero);

        numero.trim();

        if (numero == linhaDesejada) {

            Serial.println("\nINFORMACOES DA LINHA:");

            Serial.print("Numero: ");
            Serial.println(numero);

            Serial.print("Nome: ");
            Serial.println(obterCampo(campos, colNome));

            Serial.print("Tipo: ");
            Serial.println(obterCampo(campos, colTipo));

            Serial.print("Cor: #");
            Serial.println(obterCampo(campos, colCor));

            Serial.print("Cor do texto: #");
            Serial.println(obterCampo(campos, colCorTexto));

            encontrada = true;

            break;
        }
    }

    arquivo.close();

    if (!encontrada) {

        Serial.println("Linha nao encontrada no routes.txt.");
    }
}


// =====================================================
// 14. CONSULTAR PONTO MAIS PROXIMO
// =====================================================

void verificarPontoMaisProximo() {

    // Primeiro obtem uma coordenada GPS valida.
    if (!obterLocalizacaoGPS()) {
        return;
    }

    // Depois procura o ponto na base local GTFS.
    if (!encontrarPontoMaisProximo()) {
        return;
    }

    // Procura o codigo oficial na API SPTrans.
    if (!buscarCodigoParadaSPTrans()) {

        Serial.println(
            "\nNao foi possivel associar o ponto a API."
        );

        return;
    }

    Serial.println(
        "\nDeseja consultar as previsoes de chegada? (S/N)"
    );

    String resposta = Serial.readStringUntil('\n');

    resposta.trim();

    if (resposta.equalsIgnoreCase("S")) {

        consultarQuadroHorarios();

    } else {

        Serial.println("Consulta de previsoes cancelada.");
    }
}


// =====================================================
// 15. MENU PRINCIPAL
// =====================================================

void mostrarMenu() {

    Serial.println("\n======================================");
    Serial.println("       SISTEMA DE ONIBUS SP");
    Serial.println("======================================");

    Serial.println("1 - Consultar linha de onibus");
    Serial.println("2 - Encontrar ponto mais proximo");
    Serial.println("3 - Consultar previsoes de chegada");
    Serial.println("4 - Refazer autenticacao SPTrans");

    Serial.println("0 - Sair da consulta");

    Serial.println("======================================");

    Serial.print("Escolha uma opcao: ");
}


// =====================================================
// 16. SETUP
// =====================================================

void setup() {

    Serial.begin(115200);

    // Tempo para estabilizar o Monitor Serial.
    delay(1000);

    Serial.println("\nInicializando sistema...");

    // Inicializa GPS.
    MinhaSerial1.begin(
        9600,
        SERIAL_8N1,
        GPS_RX,
        GPS_TX
    );

    // Inicializa cartao SD.
    if (!SD.begin(SD_CS)) {

        Serial.println("ERRO: cartao SD nao inicializado.");

    } else {

        Serial.println("Cartao SD inicializado.");
    }

    // Configuracao HTTPS.
    // Apenas para prototipagem e testes.
    // Em producao, configure o certificado CA.
    cliente.setInsecure();

    // Configura timeout da leitura serial.
    Serial.setTimeout(30000);

    // Conecta ao Wi-Fi.
    if (conectarWiFi()) {

        // Realiza autenticacao.
        if (!fazerLogin()) {

            Serial.println(
                "Nao foi possivel autenticar na SPTrans."
            );
        }

    }

    Serial.println("\nSistema inicializado!");

    estado = 0;
}


// =====================================================
// 17. LOOP PRINCIPAL
// =====================================================

void loop() {

    // Mostra o menu quando o sistema estiver no estado inicial.
    if (estado == 0) {

        mostrarMenu();

        estado = 1;
    }

    // Aguarda a opcao do usuario.
    if (Serial.available() > 0) {

        String opcao = Serial.readStringUntil('\n');

        opcao.trim();

        if (opcao == "1") {

            consultarLinhaOnibus();

            estado = 0;

        } else if (opcao == "2") {

            verificarPontoMaisProximo();

            estado = 0;

        } else if (opcao == "3") {

            if (codigoParadaSPTrans > 0) {

                consultarQuadroHorarios();

            } else {

                Serial.println(
                    "Primeiro encontre um ponto usando a opcao 2."
                );
            }

            estado = 0;

        } else if (opcao == "4") {

            cookie = "";

            if (fazerLogin()) {

                Serial.println("Nova sessao autenticada.");

            } else {

                Serial.println("Falha na autenticacao.");
            }

            estado = 0;

        } else if (opcao == "0") {

            Serial.println("Consulta encerrada.");

            estado = 0;

            delay(1000);

        } else {

            Serial.println("Opcao invalida.");

            estado = 0;
        }
    }

    // Mantem o GPS recebendo dados mesmo fora das consultas.
    while (MinhaSerial1.available() > 0) {

        gps.encode(MinhaSerial1.read());
    }

    delay(10);
}
