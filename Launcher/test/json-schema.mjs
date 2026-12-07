// Checks a value against a JSON Schema (2020-12), for the keywords Docs/api's schemas use. The
// launcher has no dependencies, so this is enough of a validator for the tests, and no more: a
// keyword it doesn't know throws, so a schema can't pass by being misread.

const kAnnotations = new Set(["$schema", "$id", "$defs", "title", "description", "default", "format"]);

/** The errors found in `value` against `schema`, as "path: message" strings; none means it passes. */
export function validate(schema, value) {
  const errors = [];
  check(schema, value, "$", schema, errors);
  return errors;
}

function check(schema, value, path, root, errors) {
  for (const [keyword, rule] of Object.entries(schema)) {
    if (kAnnotations.has(keyword)) {
      continue;
    }
    const keywordCheck = kKeywords[keyword];
    if (!keywordCheck) {
      throw new Error(`json-schema.mjs doesn't know the keyword "${keyword}" (at ${path})`);
    }
    keywordCheck(rule, value, path, root, errors, schema);
  }
}

function resolve(ref, root) {
  if (!ref.startsWith("#/")) {
    throw new Error(`only local references are supported: ${ref}`);
  }
  return ref
    .slice(2)
    .split("/")
    .reduce((node, key) => {
      if (!(key in node)) {
        throw new Error(`unresolved reference ${ref}`);
      }
      return node[key];
    }, root);
}

const typeOf = (value) => {
  if (value === null) return "null";
  if (Array.isArray(value)) return "array";
  if (typeof value === "number") return Number.isInteger(value) ? "integer" : "number";
  return typeof value;
};

const isType = (value, type) =>
  type === "number" ? typeof value === "number" && Number.isFinite(value) : typeOf(value) === type;

const passes = (schema, value, root) => {
  const errors = [];
  check(schema, value, "$", root, errors);
  return errors.length === 0;
};

const isObject = (value) => typeOf(value) === "object";
const length = (text) => [...text].length; // in code points, as JSON Schema counts

const kKeywords = {
  $ref(ref, value, path, root, errors) {
    check(resolve(ref, root), value, path, root, errors);
  },
  type(type, value, path, root, errors) {
    const types = Array.isArray(type) ? type : [type];
    if (!types.some((t) => isType(value, t))) {
      errors.push(`${path}: is ${typeOf(value)}, not ${types.join(" or ")}`);
    }
  },
  const(expected, value, path, root, errors) {
    if (JSON.stringify(expected) !== JSON.stringify(value)) {
      errors.push(`${path}: must be ${JSON.stringify(expected)}`);
    }
  },
  enum(choices, value, path, root, errors) {
    if (!choices.some((choice) => JSON.stringify(choice) === JSON.stringify(value))) {
      errors.push(`${path}: ${JSON.stringify(value)} is not one of ${choices.join(", ")}`);
    }
  },
  required(names, value, path, root, errors) {
    if (isObject(value)) {
      for (const name of names.filter((name) => !(name in value))) {
        errors.push(`${path}: lacks "${name}"`);
      }
    }
  },
  properties(properties, value, path, root, errors) {
    if (isObject(value)) {
      for (const [name, schema] of Object.entries(properties)) {
        if (name in value) {
          check(schema, value[name], `${path}.${name}`, root, errors);
        }
      }
    }
  },
  items(schema, value, path, root, errors, parent) {
    if (Array.isArray(value)) {
      const first = parent.prefixItems?.length ?? 0;
      value.slice(first).forEach((item, i) => check(schema, item, `${path}[${first + i}]`, root, errors));
    }
  },
  prefixItems(schemas, value, path, root, errors) {
    if (Array.isArray(value)) {
      schemas.forEach((schema, i) => i < value.length && check(schema, value[i], `${path}[${i}]`, root, errors));
    }
  },
  minItems(n, value, path, root, errors) {
    if (Array.isArray(value) && value.length < n) errors.push(`${path}: fewer than ${n} items`);
  },
  maxItems(n, value, path, root, errors) {
    if (Array.isArray(value) && value.length > n) errors.push(`${path}: more than ${n} items`);
  },
  minLength(n, value, path, root, errors) {
    if (typeof value === "string" && length(value) < n) errors.push(`${path}: shorter than ${n}`);
  },
  maxLength(n, value, path, root, errors) {
    if (typeof value === "string" && length(value) > n) errors.push(`${path}: longer than ${n}`);
  },
  pattern(pattern, value, path, root, errors) {
    if (typeof value === "string" && !new RegExp(pattern, "u").test(value)) {
      errors.push(`${path}: ${JSON.stringify(value)} doesn't match ${pattern}`);
    }
  },
  minimum(n, value, path, root, errors) {
    if (typeof value === "number" && value < n) errors.push(`${path}: below ${n}`);
  },
  exclusiveMinimum(n, value, path, root, errors) {
    if (typeof value === "number" && value <= n) errors.push(`${path}: not above ${n}`);
  },
  maximum(n, value, path, root, errors) {
    if (typeof value === "number" && value > n) errors.push(`${path}: above ${n}`);
  },
  allOf(schemas, value, path, root, errors) {
    for (const schema of schemas) {
      check(schema, value, path, root, errors);
    }
  },
  anyOf(schemas, value, path, root, errors) {
    if (!schemas.some((schema) => passes(schema, value, root))) {
      errors.push(`${path}: matches none of the ${schemas.length} forms`);
    }
  },
  additionalProperties(rule, value, path, root, errors, parent) {
    if (!isObject(value)) return;
    const named = Object.keys(parent.properties ?? {});
    for (const [key, item] of Object.entries(value)) {
      if (named.includes(key)) continue;
      if (rule === false) errors.push(`${path}: ${key} is not allowed`);
      else if (isObject(rule)) check(rule, item, `${path}.${key}`, root, errors);
    }
  },
  propertyNames(rule, value, path, root, errors) {
    if (!isObject(value)) return;
    for (const key of Object.keys(value)) check(rule, key, `${path}[name ${key}]`, root, errors);
  },
  minProperties(n, value, path, root, errors) {
    if (isObject(value) && Object.keys(value).length < n) errors.push(`${path}: fewer than ${n} properties`);
  },
  uniqueItems(unique, value, path, root, errors) {
    if (unique && Array.isArray(value) && new Set(value.map((v) => JSON.stringify(v))).size !== value.length) {
      errors.push(`${path}: items repeat`);
    }
  },
  oneOf(schemas, value, path, root, errors) {
    const matches = schemas.filter((schema) => passes(schema, value, root)).length;
    if (matches !== 1) {
      errors.push(`${path}: matches ${matches} of the ${schemas.length} forms, not exactly one`);
    }
  },
};
